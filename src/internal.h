/* internal.h - Veridoc 内部共享定义（不对外暴露） */
#ifndef VD_INTERNAL_H
#define VD_INTERNAL_H

#include "veridoc.h"

#include <dwarf.h>
#include <libdwarf.h>
#include <elf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ELF 符号 */
typedef struct {
    char *name;
    unsigned long value;
    unsigned long size;
    int type;
    int binding;
} vd_symbol_t;

/* DWARF 行号表条目 */
typedef struct {
    unsigned long addr;
    char *file;
    int line;
} vd_line_entry_t;

/* DWARF 变量描述（简化） */
typedef struct {
    char *name;
    long offset;             /* 相对帧基址的偏移（可能通过 location 计算） */
    int has_location;
} vd_var_t;

struct vd_debugger {
    char *path;              /* 可执行文件绝对路径 */
    pid_t pid;               /* 被调试进程 PID */
    int running;             /* 进程是否在运行 */
    int initialized;         /* 是否已加载可执行文件 */

    /* 断点 */
    vd_breakpoint_t *bps;
    int bp_count;
    int bp_cap;

    /* 命令行参数 */
    char **args;
    int argc;

    /* ELF 符号（排序，便于二分查找） */
    vd_symbol_t *symbols;
    int symbol_count;

    /* DWARF 行号表 */
    vd_line_entry_t *lines;
    int line_count;

    /* 当前停止状态 */
    int stop_signal;
    unsigned long stop_addr;

    unsigned long load_base;  /* PIE 加载基址（非 PIE 为 0） */
};

/* ---- src/pie.c ---- */
unsigned long vd_get_load_base(pid_t pid, const char *path);

/* ---- src/elf_info.c ---- */
int vd_elf_load(vd_debugger_t *dbg);
void vd_elf_free(vd_debugger_t *dbg);
unsigned long vd_elf_lookup_symbol(const vd_debugger_t *dbg, const char *name);
int vd_elf_lookup_by_addr(const vd_debugger_t *dbg, unsigned long addr,
                          char *buf, size_t len);

/* ---- src/dwarf_info.c ---- */
int vd_dwarf_load(vd_debugger_t *dbg);
void vd_dwarf_free(vd_debugger_t *dbg);
int vd_dwarf_addr_to_line(const vd_debugger_t *dbg, unsigned long addr,
                          char *file, size_t file_len, int *line);
unsigned long vd_dwarf_line_to_addr(const vd_debugger_t *dbg,
                                    const char *file, int line);

/* ---- src/breakpoint.c ---- */
int vd_bp_init(vd_debugger_t *dbg);
void vd_bp_free(vd_debugger_t *dbg);
int vd_bp_insert(vd_debugger_t *dbg, unsigned long addr, const char *location);
int vd_bp_remove(vd_debugger_t *dbg, int number);
vd_breakpoint_t *vd_bp_find_by_addr(vd_debugger_t *dbg, unsigned long addr);
int vd_bp_enable_all(vd_debugger_t *dbg);
int vd_bp_disable_all(vd_debugger_t *dbg);
int vd_bp_activate_all(vd_debugger_t *dbg);   /* 进程启动后把断点写入内存 */
int vd_bp_restore_all(vd_debugger_t *dbg);

/* ---- 工具函数 ---- */
void *vd_xmalloc(size_t n);
void *vd_xrealloc(void *p, size_t n);
char *vd_xstrdup(const char *s);
char *vd_path_absolute(const char *path);

#endif /* VD_INTERNAL_H */
