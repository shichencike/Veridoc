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

/* 调试器对象 */
struct vd_debugger {
    char *path;              /* 可执行文件绝对路径 */
    long long pid;           /* 进程 ID（Windows 存 DWORD） */
    int running;
    int initialized;

    /* 断点（公共层管理） */
    vd_breakpoint_t *bps;
    int bp_count;
    int bp_cap;

    /* 命令行参数 */
    char **args;
    int argc;

    /* 符号与行号（后端填充） */
    vd_symbol_t *symbols;
    int symbol_count;
    vd_line_entry_t *lines;
    int line_count;

    /* 当前停止状态 */
    int stop_signal;
    unsigned long stop_addr;

    /* 加载基址（POSIX: PIE 基址；Windows: PE 映像基址） */
    unsigned long load_base;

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

/* ---- 公共层实现（platform/breakpoint_common.c）---- */
void vd_bp_common_init(vd_debugger_t *dbg);
void vd_bp_common_free(vd_debugger_t *dbg);
int  vd_bp_common_insert(vd_debugger_t *dbg, unsigned long addr, const char *location);
int  vd_bp_common_remove(vd_debugger_t *dbg, int number);
vd_breakpoint_t *vd_bp_common_find_by_addr(vd_debugger_t *dbg, unsigned long addr);
void vd_bp_restore_byte(vd_debugger_t *dbg, vd_breakpoint_t *bp);
void vd_bp_insert_byte(vd_debugger_t *dbg, vd_breakpoint_t *bp);
int  vd_bp_activate_all(vd_debugger_t *dbg);
int  vd_bp_disable_all(vd_debugger_t *dbg);

/* ---- 平台后端实现：内存字读写 ---- */
int vd_platform_read_word(const vd_debugger_t *dbg, unsigned long addr, unsigned long *word);
int vd_platform_write_word(const vd_debugger_t *dbg, unsigned long addr, unsigned long word);

/* ---- 符号 / 行号后端 ---- */
int  vd_sym_load(vd_debugger_t *dbg);
void vd_sym_free(vd_debugger_t *dbg);
unsigned long vd_sym_lookup(const vd_debugger_t *dbg, const char *name);
int  vd_sym_by_addr(const vd_debugger_t *dbg, unsigned long rel, char *buf, size_t len);
int  vd_lines_load(vd_debugger_t *dbg);
void vd_lines_free(vd_debugger_t *dbg);
int  vd_line_by_addr(const vd_debugger_t *dbg, unsigned long rel,
                     char *file, size_t file_len, int *line);
unsigned long vd_addr_by_line(const vd_debugger_t *dbg, const char *file, int line);

/* ---- POSIX: PIE 基址 ---- */
unsigned long vd_get_load_base(pid_t pid, const char *path);

/* ---- 工具 ---- */
void *vd_xmalloc(size_t n);
void *vd_xrealloc(void *p, size_t n);
char *vd_xstrdup(const char *s);
char *vd_path_absolute(const char *path);

#endif /* VD_INTERNAL_H */
