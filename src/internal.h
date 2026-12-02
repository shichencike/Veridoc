/* internal.h - Veridoc 内部共享定义（后端 + 公共层） */
#ifndef VD_INTERNAL_H
#define VD_INTERNAL_H

#include "veridoc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 编译期平台标识 */
#if defined(_WIN32) || defined(__MINGW32__)
#  define VD_WINDOWS 1
#  include <windows.h>
#else
#  define VD_POSIX 1
#  include <sys/types.h>
#endif

/* 符号表条目（POSIX: ELF；Windows: PE/COFF） */
typedef struct {
    char *name;
    unsigned long value;
    unsigned long size;
    int type;
    int binding;
} vd_symbol_t;

/* 源码行表条目 */
typedef struct {
    unsigned long addr;
    char *file;
    int line;
} vd_line_entry_t;

/* ---- DWARF 常量（公共定义，值遵循 DWARF 规范，避免依赖 libdwarf 头文件）---- */
#define VD_ATE_address       0x01
#define VD_ATE_boolean       0x02
#define VD_ATE_float         0x04
#define VD_ATE_signed        0x05
#define VD_ATE_signed_char   0x06
#define VD_ATE_unsigned      0x07
#define VD_ATE_unsigned_char 0x08

#define VD_OP_addr           0x03
#define VD_OP_deref          0x06
#define VD_OP_const1u        0x08
#define VD_OP_const1s        0x09
#define VD_OP_const2u        0x0a
#define VD_OP_const2s        0x0b
#define VD_OP_const4u        0x0c
#define VD_OP_const4s        0x0d
#define VD_OP_const8u        0x0e
#define VD_OP_const8s        0x0f
#define VD_OP_plus_uconst    0x23
#define VD_OP_constu         0x28
#define VD_OP_consts         0x29
#define VD_OP_lit0           0x30
#define VD_OP_lit31          0x4f
#define VD_OP_reg0           0x50
#define VD_OP_reg31          0x6f
#define VD_OP_breg0          0x70
#define VD_OP_breg31         0x8f
#define VD_OP_fbreg          0x91
#define VD_OP_deref_size     0x94
#define VD_OP_call_frame_cfa 0x9c
#define VD_OP_stack_value    0x9f
#define VD_OP_neg            0x14
#define VD_OP_abs            0x19
#define VD_OP_and            0x20
#define VD_OP_or             0x21
#define VD_OP_plus           0x22
#define VD_OP_minus          0x1c
#define VD_OP_mul            0x1e
#define VD_OP_div            0x1f
#define VD_OP_shl            0x24
#define VD_OP_shr            0x25
#define VD_OP_not            0x26
#define VD_OP_xor            0x27

/* DW_CFA 指令（用于 CFA 解释器） */
#define VD_CFA_advance_loc        0x40
#define VD_CFA_offset             0x80
#define VD_CFA_set_loc            0x01
#define VD_CFA_advance_loc1       0x02
#define VD_CFA_advance_loc2       0x03
#define VD_CFA_advance_loc4       0x04
#define VD_CFA_restore            0xc0
#define VD_CFA_offset_extended    0x05
#define VD_CFA_restore_extended   0x06
#define VD_CFA_remember_state     0x0a
#define VD_CFA_restore_state      0x0b
#define VD_CFA_def_cfa            0x0c
#define VD_CFA_def_cfa_register   0x0d
#define VD_CFA_def_cfa_offset     0x0e
#define VD_CFA_def_cfa_sf         0x12
#define VD_CFA_def_cfa_offset_sf  0x13

/* ---- DWARF 变量求值（加载时解码为纯数据，求值时执行表达式栈）---- */

/* 一条 DWARF location 操作 */
typedef struct {
    unsigned char op;    /* DW_OP_* 操作码 */
    long long num;       /* 操作数（fbreg/breg 偏移或常量，已解码为有符号） */
} vd_loc_op_t;

/* 结构体/类成员描述 */
typedef struct {
    char *name;                    /* 成员名（继承基类为 NULL） */
    unsigned long offset;          /* 相对聚合对象起始的字节偏移 */
    int encoding;                  /* DW_ATE_*；-1 表示嵌套聚合 */
    unsigned long byte_size;
    /* 位域：bit_size > 0 表示是位域；bit_offset 为相对存储单元的位偏移 */
    unsigned bit_size;
    unsigned bit_offset;
    vd_loc_op_t *type_ops;         /* 预留：成员自身 location */
    int type_op_count;
    struct vd_type_desc *nested;   /* 嵌套类型（结构体/类），否则 NULL */
} vd_member_desc_t;

/* 类型描述：结构体/类/联合体、数组、指针共用。
 * 数组与指针用 elem_size/elem_encoding/elem_type 描述其“元素”，
 * 使 arr[i] 与 p[i] 能走同一套索引逻辑。 */
typedef struct vd_type_desc {
    char *name;
    unsigned long byte_size;        /* 类型自身字节大小 */
    vd_member_desc_t *members;      /* 结构体/类成员 */
    int member_count;
    int is_array;                   /* 1 = 数组 */
    int is_pointer;                 /* 1 = 指针/引用 */
    unsigned long elem_size;        /* 元素（或指针指向类型）的字节大小 */
    unsigned long elem_count;       /* 数组元素个数；0 = 未知 */
    int elem_encoding;              /* 元素编码；-1 = 聚合 */
    struct vd_type_desc *elem_type; /* 元素/指向的聚合类型，基础类型时为 NULL */

    /* STL 容器（目前 std::vector）：元素个数运行时由两指针差算出。
     * begin_off/end_off 是 _M_start/_M_finish 相对容器对象起始的偏移；
     * elem_ptr 借用 _M_start 的指针类型（含 elem_size/encoding/type），
     * 该指针仍由本类型的成员树持有并释放，此处不再单独释放。 */
    int is_stl_vector;
    unsigned long stl_begin_off, stl_end_off;
    struct vd_type_desc *stl_elem_ptr;

    /* STL 字符串（std::basic_string<char>）：_M_p 指向字符数据，
     * _M_string_length 是长度；SSO 时 _M_p 指向对象内 obj+stl_str_local_off。 */
    int is_stl_string;
    unsigned long stl_str_p_off, stl_str_len_off, stl_str_local_off;

    /* STL 关联容器（std::map）：红黑树。root_off 是根指针相对容器对象起始的偏移；
     * node_left/right/pair_off 是节点内 _M_left/_M_right/value(pair) 的偏移；
     * pair_type 描述键值类型（成员 first/second），借用，不单独释放。 */
    int is_stl_map;
    unsigned long stl_map_root_off;
    unsigned long stl_map_left_off, stl_map_right_off, stl_map_pair_off;
    struct vd_type_desc *stl_map_pair_type;
} vd_type_desc_t;

/* 变量描述 */
typedef struct {
    char *name;
    vd_loc_op_t *ops;
    int op_count;
    int encoding;        /* DW_ATE_* */
    unsigned long byte_size;
    vd_type_desc_t *type;  /* 非 NULL 表示为结构体/类，可展开成员 */
    int is_param;
    unsigned long scope_low, scope_high;  /* 作用域相对地址范围（含） */
} vd_var_desc_t;

/* 函数描述（含其局部变量/参数） */
typedef struct {
    char *name;
    unsigned long low, high;   /* 相对地址 [low, high) */
    vd_var_desc_t *vars;
    int var_count;
} vd_func_desc_t;

/* CFI 条目：缓存 FDE 的原始指令，求值时按 PC 解释出 CFA 规则 */
typedef struct {
    unsigned long low_pc, high_pc;
    unsigned char *init_ops;   /* CIE initial instructions */
    size_t init_len;
    unsigned char *fde_ops;    /* FDE 自己的 CFI 指令 */
    size_t fde_len;
    unsigned code_align;       /* CIE code_alignment_factor */
    long data_align;           /* CIE data_alignment_factor */
} vd_cfi_t;

/* 被调试进程的一个线程 */
typedef struct {
    long long tid;           /* 线程 ID（POSIX: tid / Windows: 线程 ID） */
    int stopped;             /* 1 = 当前处于停止状态 */
    int stop_signal;         /* 导致本次停止的信号（0 = 无） */
    int started;             /* 1 = 已放行过首次启动事件 */
    unsigned long long stop_addr;  /* 停止时的指令地址 */
} vd_thread_t;

/* 调试器对象 */
struct vd_debugger {
    char *path;              /* 可执行文件绝对路径 */
    long long pid;           /* 当前焦点线程 ID（Windows 存 DWORD） */
    long long main_pid;      /* 进程主线程 ID（用于 /proc 查询、kill） */
    int running;
    int initialized;
    int attached;            /* 1 = 由 attach 接入（退出时 detach 而非 kill） */

    /* 线程表（公共层管理；posix 顺序即创建顺序） */
    vd_thread_t *threads;
    int thread_count;
    int thread_cap;
    int cur_thread;          /* 焦点线程在 threads[] 中的索引，-1 = 无 */
    int all_stop;            /* 1 = 其余线程已因 all-stop 暂停 */

    /* 断点（公共层管理） */
    vd_breakpoint_t *bps;
    int bp_count;
    int bp_cap;

    /* 监视点（公共层管理，最多 4 个：DR0-DR3） */
    vd_watchpoint_t *watches;
    int watch_count;
    int watch_cap;

    /* 捕获点（信号 / 异常断点，公共层管理） */
    vd_catchpoint_t *catches;
    int catch_count;
    int catch_cap;

    /* 命令行参数 */
    char **args;
    int argc;

    /* 符号与行号（后端填充） */
    vd_symbol_t *symbols;
    int symbol_count;
    int symbol_cap;          /* symbols 数组容量（ELF 侧按实际数量分配，不填） */
    vd_line_entry_t *lines;
    int line_count;

    /* DWARF 变量与函数描述（后端填充） */
    vd_func_desc_t *funcs;
    int func_count;
    vd_cfi_t *cfis;
    int cfi_count;

    /* 当前停止状态 */
    int stop_signal;
    unsigned long long stop_addr;
    int catch_hit_signal;    /* >0 表示本次停止由该信号捕获点触发 */
    int signal_reported;     /* 1 = 该信号已向用户报告过，继续时原样转发 */

    /* 源码列表翻页状态（list 命令用） */
    char *list_file;         /* 上次列出的文件路径 */
    int list_line;           /* 上次列出的中心行（0 = 尚无） */

    /* until 期间要跳过的断点地址（循环体内断点会被反复命中） */
    unsigned long long until_skip_addr;

    /* 当前选中栈帧（0 = 栈顶）；saved_regs 是该帧求值上下文 */
    int cur_frame;
    int frame_regs_valid;
    vd_regs_t frame_regs;

    /* 运行时加载基址（POSIX: PIE 基址；Windows: PE 映像基址），必须 64 位 */
    unsigned long long load_base;
    int elf_pie;             /* 1 = PIE（ET_DYN），符号/DWARF 地址需加基址 */

    /* DLL 注入用：POSIX 侧借用目标栈，需要记住原 rsp */
    int inject_rsp_saved;
    unsigned long long inject_saved_rsp;

#ifdef VD_WINDOWS
    HANDLE h_process;        /* 被调试进程句柄 */
    HANDLE h_thread;         /* 当前线程句柄 */
    DWORD  process_id;
    DWORD  thread_id;
    void  *debug_event;      /* DEBUG_EVENT 缓存 */
#else
    int aux;                 /* POSIX 预留 */
#endif
};

/* ---- 线程表公共管理（platform/thread_common.c）---- */
void vd_thread_common_init(vd_debugger_t *dbg);
void vd_thread_common_free(vd_debugger_t *dbg);
int  vd_thread_find(vd_debugger_t *dbg, long long tid);
int  vd_thread_add(vd_debugger_t *dbg, long long tid);
int  vd_thread_remove(vd_debugger_t *dbg, long long tid);
vd_thread_t *vd_thread_current(vd_debugger_t *dbg);
int  vd_thread_select(vd_debugger_t *dbg, int number);   /* 1 起编号 */

/* ---- 公共层实现（platform/breakpoint_common.c）---- */
void vd_bp_common_init(vd_debugger_t *dbg);
void vd_bp_common_free(vd_debugger_t *dbg);
int  vd_bp_common_insert(vd_debugger_t *dbg, unsigned long long addr, const char *location);
int  vd_bp_common_remove(vd_debugger_t *dbg, int number);
vd_breakpoint_t *vd_bp_common_find_by_addr(vd_debugger_t *dbg, unsigned long long addr);
void vd_bp_restore_byte(vd_debugger_t *dbg, vd_breakpoint_t *bp);
void vd_bp_insert_byte(vd_debugger_t *dbg, vd_breakpoint_t *bp);
int  vd_bp_activate_all(vd_debugger_t *dbg);
int  vd_bp_disable_all(vd_debugger_t *dbg);

/* ---- 监视点公共管理（platform/breakpoint_common.c）---- */
void vd_watch_common_init(vd_debugger_t *dbg);
void vd_watch_common_free(vd_debugger_t *dbg);
int  vd_watch_common_add(vd_debugger_t *dbg, unsigned long long addr,
                         unsigned long size, int type, const char *expr);
int  vd_watch_common_remove(vd_debugger_t *dbg, int number);
vd_watchpoint_t *vd_watch_common_find_by_dr(vd_debugger_t *dbg, int dr);
void vd_watch_clear_all(vd_debugger_t *dbg);

/* ---- 捕获点公共管理（platform/breakpoint_common.c）---- */
void vd_catch_common_init(vd_debugger_t *dbg);
void vd_catch_common_free(vd_debugger_t *dbg);
int  vd_catch_common_add(vd_debugger_t *dbg, int signo, const char *name);
int  vd_catch_common_remove(vd_debugger_t *dbg, int number);
int  vd_catch_common_has(vd_debugger_t *dbg, int signo);
void vd_catch_common_hit(vd_debugger_t *dbg, int signo);

/* ---- 平台后端实现：调试寄存器（DR0-DR3 / DR6 / DR7）---- */
/* type: 0 = 写, 1 = 读, 2 = 读写；size: 1 / 2 / 4 / 8 */
int vd_platform_set_debug_reg(const vd_debugger_t *dbg, int dr,
                              unsigned long long addr, unsigned long size, int type);
int vd_platform_clear_debug_reg(const vd_debugger_t *dbg, int dr);
/* 返回命中的寄存器位掩码（bit0-3 对应 DR0-3），并清除状态位 */
int vd_platform_debug_hit_mask(const vd_debugger_t *dbg);

/* ---- 平台后端实现：内存字读写（地址与字均按 64 位）---- */
int vd_platform_read_word(const vd_debugger_t *dbg, unsigned long long addr, unsigned long long *word);
int vd_platform_write_word(const vd_debugger_t *dbg, unsigned long long addr, unsigned long long word);

/* ---- 符号 / 行号后端 ---- */
int  vd_sym_load(vd_debugger_t *dbg);
void vd_sym_free(vd_debugger_t *dbg);
unsigned long vd_sym_lookup(const vd_debugger_t *dbg, const char *name);
int  vd_sym_by_addr(const vd_debugger_t *dbg, unsigned long rel, char *buf, size_t len);

/* 按名字查符号的地址/大小/类别；is_object=1 表示数据对象（全局/静态变量）。
 * 供 print / set 在 DWARF 作用域查找失败后回退使用。 */
int vd_sym_query(const vd_debugger_t *dbg, const char *name,
                 unsigned long *addr, unsigned long *size, int *is_object);
int  vd_lines_load(vd_debugger_t *dbg);
void vd_lines_free(vd_debugger_t *dbg);
int  vd_line_by_addr(const vd_debugger_t *dbg, unsigned long rel,
                     char *file, size_t file_len, int *line);
unsigned long vd_addr_by_line(const vd_debugger_t *dbg, const char *file, int line);

/* ---- 源码文件读取（src/source.c，平台无关）---- */
int  vd_source_total_lines(const char *path);
int  vd_source_read(const char *path, int first, int last,
                    char ***out_lines, int *out_count);
void vd_source_free(char **lines, int count);
int  vd_source_readable(const char *path);
/* 函数入口 -> 函数体第一行（跳过 prologue），无调试信息时返回入口本身 */
unsigned long vd_prologue_end(const vd_debugger_t *dbg, unsigned long entry);
/* 规范化源码路径：相对路径按 DW_AT_comp_dir 补全，再退化为"按文件名在行号表中反查" */
void vd_source_resolve(const vd_debugger_t *dbg, const char *in,
                       char *out, size_t out_len);
/* DWARF 编译目录（DW_AT_comp_dir）；无调试信息返回 NULL */
const char *vd_comp_dir(void);

/* ---- DWARF 变量描述后端（ELF / PE 内嵌 DWARF，共用 libdwarf）---- */
int  vd_vars_load(vd_debugger_t *dbg);
void vd_vars_free(vd_debugger_t *dbg);
void vd_type_free(vd_type_desc_t *t);   /* 释放聚合类型描述（公共层复用） */

/* DWARF 地址归一化基址：ELF=0，PE=ImageBase */
unsigned long long vd_dwarf_addr_base(const vd_debugger_t *dbg);

/* ---- POSIX: PIE 基址（运行时地址，64 位）---- */
unsigned long long vd_get_load_base(pid_t pid, const char *path);


/* ---- POSIX: 信号处置查询（调试器在信号陷阱处重启程序时使用）----
 * 返回 0 = 默认动作（调试器需自行接管，否则进程会被该信号杀死），
 *      1 = 用户装了处理器（丢弃陷阱即可，恢复执行后内核会重新投递），
 *      2 = 显式忽略，负数 = 查询失败。 */
int vd_sig_is_handled(pid_t pid, int signo);

/* ---- DWARF 变量求值（公共层 var_eval.c）---- */
vd_status_t vd_eval_variable(vd_debugger_t *dbg, const char *name, char **out);
/* 通用数值表达式求值：成功返回 0，out 为 double 值 */
int vd_eval_number(vd_debugger_t *dbg, const char *expr, double *out);
/* 条件表达式求值（条件断点用）：成功返回 0，result 为 0/1 */
int vd_eval_condition(vd_debugger_t *dbg, const char *expr, int *result);
/* 表达式运行时地址求值（监视点用）：成功返回 0，输出地址与字节大小 */
int vd_eval_expr_addr(vd_debugger_t *dbg, const char *expr,
                      unsigned long long *out_addr, unsigned long *out_size);
vd_status_t vd_info_locals(const vd_debugger_t *dbg, char ***names,
                           char ***values, int *count);
void vd_locals_free(char **names, char **values, int count);
vd_status_t vd_set_variable(vd_debugger_t *dbg, const char *name, const char *value);
unsigned long long vd_compute_cfa(const vd_debugger_t *dbg, const vd_regs_t *regs,
                                  unsigned long rel_pc);
void vd_frame_reset(vd_debugger_t *dbg);

/* ---- 远程代码执行（注入 / 函数调用共用） ---- */

/* 往缓冲里写一条 "mov r64, imm64"（REX.W + B8+rd + 立即数），返回写入后的位置。
   注入桩和函数调用桩都靠它生成机器码——桩是在目标进程里凭空执行的，
   没有链接器帮忙，只能手拼指令。 */
unsigned char *vd_emit_mov_imm64(unsigned char *w, unsigned char reg,
                                 unsigned long long v);

/* 裸续跑：不做"先越过断点"的处理，直接放行到下一次 SIGTRAP。
   注入时 rip 刚被手工改到桩上，用 vd_continue 会被它改回去。 */
vd_status_t vd_inject_continue(vd_debugger_t *dbg, unsigned long long *out_rax);

/* 在目标进程里申请一块可写内存（Windows: VirtualAllocEx；
   POSIX: 远程 mmap 取 RWX 页），失败返回 0。 */
unsigned long long vd_inject_alloc(vd_debugger_t *dbg, size_t len);
void vd_inject_free(vd_debugger_t *dbg, unsigned long long addr, size_t len);

/* ---- 工具 ---- */
void *vd_xmalloc(size_t n);
void *vd_xrealloc(void *p, size_t n);
char *vd_xstrdup(const char *s);
char *vd_path_absolute(const char *path);
char *vd_demangle(const char *name);   /* C++ 符号反修饰，失败返回 NULL */

#endif /* VD_INTERNAL_H */
