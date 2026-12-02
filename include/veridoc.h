/*
 * veridoc.h - Veridoc 公共 API
 *
 * Veridoc 是一个基于 ptrace 的原生 C 调试器库，不依赖 gdb。
 * 它提供进程控制、软件断点、符号解析、调用栈回溯、反汇编以及
 * 精确的内建文档。
 */
#ifndef VERIDOC_H
#define VERIDOC_H

#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VD_VERSION "0.2.0"

/* ------------------------------------------------------------------ */
/* 错误码                                                              */
/* ------------------------------------------------------------------ */
typedef enum {
    VD_OK = 0,
    VD_ERR_INVAL = -1,      /* 无效参数 */
    VD_ERR_SYSCALL = -2,    /* 系统调用失败 */
    VD_ERR_NOMEM = -3,      /* 内存不足 */
    VD_ERR_NOTFOUND = -4,   /* 未找到符号 / 断点等 */
    VD_ERR_STATE = -5,      /* 调试器状态不对（如未加载程序） */
    VD_ERR_PARSE = -6,      /* 解析失败 */
    VD_ERR_NOTSUP = -7      /* 该位置/类型暂不支持 */
} vd_status_t;

/* ------------------------------------------------------------------ */
/* 断点                                                                */
/* ------------------------------------------------------------------ */
typedef struct vd_breakpoint {
    unsigned long long addr; /* 断点运行时地址（64 位，兼容 Windows LLP64） */
    unsigned long rel_addr;  /* 相对地址（符号/DWARF 的原始值，PIE 需加基址） */
    unsigned long orig_byte; /* 被替换的原始字节（低 8 位有效） */
    char *location;          /* 用户给出的位置描述（函数/地址/文件:行） */
    char *condition;         /* 条件表达式，NULL = 无条件断点 */
    int enabled;             /* 1 = 启用 */
    int activated;           /* 1 = 已写入进程内存（内部使用） */
    int hit_count;           /* 命中次数 */
    int temporary;           /* 1 = 一次性断点，命中后自动删除（tbreak / until 用） */
    int ignore_count;        /* 还需忽略的命中次数（ignore 命令） */
} vd_breakpoint_t;

/* ------------------------------------------------------------------ */
/* 监视点（数据断点，基于 x86 调试寄存器 DR0-DR3）                      */
/* ------------------------------------------------------------------ */
typedef struct vd_watchpoint {
    unsigned long long addr; /* 被监视的运行时地址（64 位） */
    unsigned long size;      /* 监视宽度：1 / 2 / 4 / 8 字节 */
    int type;                /* 0 = 写, 1 = 读, 2 = 读写 */
    int enabled;
    int hit_count;
    char *expr;              /* 用户给出的表达式 */
    int dr;                  /* 占用的调试寄存器编号 0-3，-1 = 未分配 */
} vd_watchpoint_t;

/* ------------------------------------------------------------------ */
/* 捕获点（信号 / 异常断点）                                            */
/* ------------------------------------------------------------------ */
typedef struct vd_catchpoint {
    int signo;               /* 信号编号（POSIX signal(7) / Windows 映射） */
    char *name;              /* 用户给出的名称，如 "SIGSEGV" */
    int enabled;
    int hit_count;
} vd_catchpoint_t;

/* ------------------------------------------------------------------ */
/* 栈帧                                                                */
/* ------------------------------------------------------------------ */
typedef struct vd_frame {
    int level;               /* 0 = 栈顶 */
    unsigned long long addr; /* 返回地址 / 指令地址（64 位） */
    unsigned long long rbp;  /* 帧基址 */
    unsigned long long rsp;  /* 栈指针（上层帧由 CFA 推导） */
    char *func;              /* 函数名（可能未知） */
    char *file;              /* 源文件（可能未知） */
    int line;                /* 行号（0 = 未知） */
} vd_frame_t;

/* ------------------------------------------------------------------ */
/* 调试器对象（不透明，用户不要直接访问字段）                          */
/* ------------------------------------------------------------------ */
typedef struct vd_debugger vd_debugger_t;

/* ------------------------------------------------------------------ */
/* 生命周期                                                            */
/* ------------------------------------------------------------------ */

/** 创建一个调试器实例。失败返回 NULL。 */
vd_debugger_t *vd_create(void);

/** 销毁调试器实例，终止被调试进程（若仍在运行）。 */
void vd_destroy(vd_debugger_t *dbg);

/** 加载可执行文件（解析 ELF 符号与 DWARF 调试信息）。 */
vd_status_t vd_load(vd_debugger_t *dbg, const char *path);

/** 设置被调试程序的命令行参数。 */
vd_status_t vd_set_args(vd_debugger_t *dbg, char *const argv[]);

/* ------------------------------------------------------------------ */
/* 进程控制                                                            */
/* ------------------------------------------------------------------ */

/** 启动被调试程序，停在执行入口前的 SIGTRAP。 */
vd_status_t vd_run(vd_debugger_t *dbg);

/** 取进程主映像的完整路径（attach 前装载符号用）。
 *  成功返回 VD_OK，失败返回 VD_ERR_NOTFOUND。 */
vd_status_t vd_process_image(pid_t pid, char *out, size_t out_len);

/** 单调时钟微秒数（跨平台），供 trace 记录相对时间。 */
unsigned long long vd_now_us(void);

/** 附加到一个已存在的进程。 */
vd_status_t vd_attach(vd_debugger_t *dbg, pid_t pid);

/** 在目标进程里调用一个函数（SysV x64：前 6 个整数参数走寄存器）。
 *  临时借用目标线程的上下文，返回后恢复 rip/rsp，不影响现场。
 *  只支持返回整数、参数不超过 6 个整数的函数；Windows 后端返回 VD_ERR_NOTSUP。 */
vd_status_t vd_call(vd_debugger_t *dbg, unsigned long long addr,
                    unsigned long long *ret, int nargs,
                    unsigned long long a1, unsigned long long a2,
                    unsigned long long a3, unsigned long long a4);

/** 解除附加：恢复所有断点原字节，让进程继续独立运行。
 *  attach 接入的进程在退出调试器时默认调用它（不会杀死目标进程）。 */
vd_status_t vd_detach(vd_debugger_t *dbg);

/** 把 DLL 注入正在调试的进程，并返回它在目标里的加载基址。
 *
 *  实现走的是"远程 LoadLibraryW"那一套，但不用 CreateRemoteThread：
 *  目标本来就被我们停在断点上，直接借当前线程的手执行一小段桩代码
 *  （mov rax,LoadLibraryW / mov rcx,path / call rax / int3），
 *  跑完自动停回调试器，再恢复原寄存器现场。
 *
 *  这样做的理由：CreateRemoteThread 会让目标短暂多出一个线程并真正跑起来，
 *  与调试事件流（DebugActiveProcess 的 wait 循环）互相干扰；
 *  借手执行则全程都在"我们控制的停止点"之间跳转，语义干净。
 *
 *  dll_path 可以是相对路径，内部会转成绝对路径再转 UTF-16。
 *  out_base 可为 NULL；非 NULL 时写入目标进程里的模块基址（0 = 加载失败）。
 *  只支持 Windows（返回 VD_ERR_NOTSUP）。 */
vd_status_t vd_inject_dll(vd_debugger_t *dbg, const char *dll_path,
                          unsigned long long *out_base);

/** 继续执行。返回后 dbg 处于停止状态。 */
vd_status_t vd_continue(vd_debugger_t *dbg);

/** 源码级单步进入：执行到下一行源码（会进入被调用函数）。
 *  无行号信息时退化为单条指令。 */
vd_status_t vd_step(vd_debugger_t *dbg);

/** 源码级单步跳过：执行到下一行源码，跳过函数调用。
 *  无行号信息时退化为单条指令。 */
vd_status_t vd_next(vd_debugger_t *dbg);

/** 指令级单步进入：只执行一条机器指令。 */
vd_status_t vd_stepi(vd_debugger_t *dbg);

/** 指令级单步跳过：执行一条机器指令，遇 call 则运行到其返回处。 */
vd_status_t vd_nexti(vd_debugger_t *dbg);

/** 运行到当前函数返回。 */
vd_status_t vd_finish(vd_debugger_t *dbg);

/** 把当前线程的 PC 跳到指定位置（函数名 / 文件:行 / 0x 地址）。
 *  只改 rip，不动栈与其他寄存器，因此跳跃范围内的栈状态必须自洽。 */
vd_status_t vd_jump(vd_debugger_t *dbg, const char *location);

/** 等待被调试进程的下一次停止事件。返回停止信号编号（>0）或负数错误。 */
int vd_wait(vd_debugger_t *dbg);

/** 终止被调试进程。 */
vd_status_t vd_kill(vd_debugger_t *dbg);

/** 进程是否仍在运行。 */
int vd_is_running(const vd_debugger_t *dbg);

/** 获取被调试进程 PID。 */
pid_t vd_pid(const vd_debugger_t *dbg);

/* ------------------------------------------------------------------ */
/* 断点                                                                */
/* ------------------------------------------------------------------ */

/** 在位置（函数名 / 十六进制地址 / 文件:行）设置断点。 */
vd_status_t vd_break(vd_debugger_t *dbg, const char *location);

/** 设置一次性断点：命中一次后自动删除（tbreak / until 内部使用）。 */
vd_status_t vd_break_temp(vd_debugger_t *dbg, const char *location);

/** 运行到当前行之后（跳出循环）/ 运行到指定位置。spec 语义同 list。 */
vd_status_t vd_until(vd_debugger_t *dbg, const char *spec);

/** 设置条件断点：仅当 condition 在当前帧求值为真时才停下。 */
vd_status_t vd_break_cond(vd_debugger_t *dbg, const char *location,
                          const char *condition);

/** 设置监视点（数据断点）。type: 0 = 写, 1 = 读, 2 = 读写。 */
vd_status_t vd_watch(vd_debugger_t *dbg, const char *expr, int type);

/** 按编号删除监视点（编号从 1 开始）。 */
vd_status_t vd_delete_watchpoint(vd_debugger_t *dbg, int number);

/** 获取监视点数组与数量（由调试器管理，调用者不要释放）。 */
const vd_watchpoint_t *vd_watchpoints(const vd_debugger_t *dbg, int *count);

/** 按编号删除断点（编号从 1 开始）。 */
vd_status_t vd_delete_breakpoint(vd_debugger_t *dbg, int number);

/** 修改已有断点的条件（condition 为 NULL 或空串表示清除条件）。 */
vd_status_t vd_break_set_condition(vd_debugger_t *dbg, int number,
                                   const char *condition);

/** 设置断点的忽略次数：接下来 count 次命中直接跳过，不通知用户。 */
vd_status_t vd_break_set_ignore(vd_debugger_t *dbg, int number, int count);

/** 启用 / 禁用断点。禁用时把原始字节写回，程序不再在该处停下。 */
vd_status_t vd_break_set_enabled(vd_debugger_t *dbg, int number, int enabled);

/** 获取断点数组与数量（由调试器管理，调用者不要释放）。 */
const vd_breakpoint_t *vd_breakpoints(const vd_debugger_t *dbg, int *count);

/** 取可修改的断点指针（内部用；按编号，编号从 1 开始）。 */
vd_breakpoint_t *vd_breakpoint_at(vd_debugger_t *dbg, int number);

/** 设置信号捕获点：当被调试进程收到 signo 时停下。name 如 "SIGSEGV"。 */
vd_status_t vd_catch(vd_debugger_t *dbg, int signo, const char *name);

/** 按编号删除捕获点（编号从 1 开始）。 */
vd_status_t vd_delete_catchpoint(vd_debugger_t *dbg, int number);

/** 获取捕获点数组与数量（由调试器管理，调用者不要释放）。 */
const vd_catchpoint_t *vd_catchpoints(const vd_debugger_t *dbg, int *count);

/** 信号编号转名称（如 11 -> "SIGSEGV"）；未知返回 "SIG?" 或数字串。 */
const char *vd_signal_name(int signo);

/** 本次停止是否由信号捕获点触发：返回信号编号，0 表示普通停止。 */
int vd_caught_signal(const vd_debugger_t *dbg);

/* ------------------------------------------------------------------ */
/* 寄存器与内存                                                        */
/* ------------------------------------------------------------------ */

/** 用户态寄存器集合（x86-64）。 */
typedef struct vd_regs {
    unsigned long long r15, r14, r13, r12, rbp, rbx, r11, r10, r9, r8;
    unsigned long long rax, rcx, rdx, rsi, rdi, orig_rax, rip, cs, eflags;
    unsigned long long rsp, ss, fs_base, gs_base, ds, es, fs, gs;
} vd_regs_t;

/** 读取全部通用寄存器。 */
vd_status_t vd_get_regs(const vd_debugger_t *dbg, vd_regs_t *regs);

/** 整体写回寄存器（用于临时切换上下文执行函数调用）。 */
vd_status_t vd_set_regs(vd_debugger_t *dbg, const vd_regs_t *regs);

/** 写一个寄存器（按名称，如 "rax"、"rip"）。 */
vd_status_t vd_set_reg(vd_debugger_t *dbg, const char *name, unsigned long long value);

/** 从被调试进程读取内存。 */
vd_status_t vd_read_mem(const vd_debugger_t *dbg, unsigned long long addr,
                        void *buf, size_t len);

/** 向被调试进程写入内存。 */
vd_status_t vd_write_mem(vd_debugger_t *dbg, unsigned long long addr,
                         const void *buf, size_t len);

/* ------------------------------------------------------------------ */
/* 符号与源码                                                          */
/* ------------------------------------------------------------------ */

/** 按函数名解析地址。成功返回 0 并通过 addr 输出。 */
vd_status_t vd_resolve_symbol(const vd_debugger_t *dbg, const char *name,
                              unsigned long *addr);

/** 当前加载基址（PIE/PE 的运行时偏移；非 PIE 为 0）。
 *  符号表给出的是相对地址，运行期实际地址 = 基址 + 相对地址。 */
unsigned long long vd_load_base(const vd_debugger_t *dbg);

/** 按 文件:行 解析地址。 */
vd_status_t vd_resolve_line(const vd_debugger_t *dbg, const char *file,
                            int line, unsigned long *addr);

/** 把地址解析为 文件:行。file 缓冲区由调用者提供。 */
vd_status_t vd_addr_to_line(const vd_debugger_t *dbg, unsigned long long addr,
                            char *file, size_t file_len, int *line);

/** 把地址解析为最接近的函数名。 */
vd_status_t vd_addr_to_func(const vd_debugger_t *dbg, unsigned long long addr,
                            char *func, size_t func_len);

/* ------------------------------------------------------------------ */
/* 线程                                                                */
/* ------------------------------------------------------------------ */

/** 一个被调试线程的快照（用于 info threads）。 */
typedef struct {
    int number;                    /* 1 起编号，与 thread 命令一致 */
    unsigned long long tid;        /* 系统线程 ID */
    int current;                   /* 1 = 当前焦点线程 */
    int stopped;                   /* 1 = 处于停止状态 */
    unsigned long long pc;         /* 停止时的指令地址（运行中的线程为 0） */
    char func[128];                /* 所在函数（未知则为空串） */
    char file[256];                /* 所在源文件（未知则为空串） */
    int line;                      /* 所在行号（0 = 未知） */
} vd_thread_info_t;

/** 获取线程快照数组（调用者用 vd_threads_free 释放）。 */
vd_status_t vd_list_threads(vd_debugger_t *dbg, vd_thread_info_t **out, int *count);
void vd_threads_free(vd_thread_info_t *threads, int count);

/** 切换焦点线程（1 起编号）；仅停止状态下可切换。 */
vd_status_t vd_select_thread(vd_debugger_t *dbg, int number);

/** 当前焦点线程编号（1 起）；无线程时返回 0。 */
int vd_current_thread(const vd_debugger_t *dbg);

/* ------------------------------------------------------------------ */
/* 源码查看                                                            */
/* ------------------------------------------------------------------ */

/*
 * 列出源码。spec 的解析规则（与 gdb 的 list 一致的精神，但语法更直白）：
 *   NULL / ""      → 以当前执行位置为中心
 *   "42"           → 当前文件第 42 行
 *   "file.c:42"    → 指定文件第 42 行
 *   "func"         → 函数体第一行（DWARF/符号表定位）
 *   "+" / "-"      → 从上次位置向后 / 向前翻页
 * 返回 OK 时 *out 为已排版好的多行文本（调用者用 vd_free 释放）；
 * 当前行用 "=>" 标记，行号右对齐。
 */
vd_status_t vd_list_source(vd_debugger_t *dbg, const char *spec, char **out);

/* ------------------------------------------------------------------ */
/* 调用栈与反汇编                                                      */
/* ------------------------------------------------------------------ */

/** 回溯调用栈。返回帧数组（需调用 vd_frames_free 释放）与帧数。 */
vd_frame_t *vd_backtrace(const vd_debugger_t *dbg, int max_frames, int *count);

/** 释放 vd_backtrace 返回的帧数组。 */
void vd_frames_free(vd_frame_t *frames, int count);

/** 列出当前选中帧的全部局部变量/参数；names/values 各含 count 项，需 vd_locals_free 释放。 */
vd_status_t vd_info_locals(const vd_debugger_t *dbg, char ***names,
                           char ***values, int *count);

/** 释放 vd_info_locals 返回的数组。 */
void vd_locals_free(char **names, char **values, int count);

/** 在当前选中帧设置局部变量的值（value 支持十进制/0x 十六进制/负数/浮点）。 */
vd_status_t vd_set_variable(vd_debugger_t *dbg, const char *name, const char *value);

/** 选择调用栈中的当前帧（0 = 栈顶）。成功返回 VD_OK。 */
vd_status_t vd_frame_select(vd_debugger_t *dbg, int level);

/** 返回当前选中的帧编号（0 = 栈顶）。 */
int vd_frame_current(const vd_debugger_t *dbg);

/** 反汇编指定地址附近的若干字节，结果写入 out（需 vd_free 释放）。 */
vd_status_t vd_disassemble(const vd_debugger_t *dbg, unsigned long long addr,
                           size_t max_bytes, char **out);

/* ------------------------------------------------------------------ */
/* 变量                                                                */
/* ------------------------------------------------------------------ */

/** 在当前帧按名称求值变量/表达式，结果写入 out（需 vd_free 释放）。 */
vd_status_t vd_eval(const vd_debugger_t *dbg, const char *expr, char **out);

/* ------------------------------------------------------------------ */
/* 工具                                                                */
/* ------------------------------------------------------------------ */

/** 释放库分配的字符串。 */
void vd_free(void *ptr);

/** 返回库版本字符串。 */
const char *vd_version(void);

#ifdef __cplusplus
}
#endif

#endif /* VERIDOC_H */
