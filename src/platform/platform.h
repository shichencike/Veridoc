/*
 * platform.h - 平台后端共享的内部定义
 *
 * Veridoc 用一套公共 API（include/veridoc.h）搭配两套平台后端：
 *   - posix/   : Linux 与 Termux（Android），基于 ptrace + ELF + DWARF
 *   - windows/ : Windows，基于 Win32 Debug API + PE
 *
 * 所有后端都实现 veridoc.h 中声明的函数；本文件定义后端共用的
 * 数据结构与辅助函数声明。
 */
#ifndef VD_PLATFORM_H
#define VD_PLATFORM_H

#include "veridoc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* 断点（后端共用布局）                                                */
/* ------------------------------------------------------------------ */

/* veridoc.h 中的 vd_breakpoint_t 已包含 addr/rel_addr/orig_byte/enabled/
 * activated/hit_count/location。后端直接操作该结构。 */

/* ------------------------------------------------------------------ */
/* 后端内部：断点管理（每个后端实现自己的字节读写，但结构管理共用）    */
/* ------------------------------------------------------------------ */

/* 由后端提供：读/写一个内存字（返回 0 成功） */
int vd_platform_read_word(const vd_debugger_t *dbg, unsigned long addr, unsigned long *word);
int vd_platform_write_word(vd_debugger_t *dbg, unsigned long addr, unsigned long word);

/* 通用断点管理（platform/breakpoint_common.c，纯逻辑，不碰系统调用） */
void vd_bp_common_init(vd_debugger_t *dbg);
void vd_bp_common_free(vd_debugger_t *dbg);
int  vd_bp_common_insert(vd_debugger_t *dbg, unsigned long addr, const char *location);
int  vd_bp_common_remove(vd_debugger_t *dbg, int number);
vd_breakpoint_t *vd_bp_common_find_by_addr(vd_debugger_t *dbg, unsigned long addr);

/* 恢复/插入断点字节（调用平台读写函数，保留 word 内其他字节） */
void vd_bp_restore_byte(vd_debugger_t *dbg, vd_breakpoint_t *bp);
void vd_bp_insert_byte(vd_debugger_t *dbg, vd_breakpoint_t *bp);
int  vd_bp_activate_all(vd_debugger_t *dbg);
int  vd_bp_disable_all(vd_debugger_t *dbg);

/* ------------------------------------------------------------------ */
/* 通用工具                                                            */
/* ------------------------------------------------------------------ */

void *vd_xmalloc(size_t n);
void *vd_xrealloc(void *p, size_t n);
char *vd_xstrdup(const char *s);

/* 平台相关的绝对路径转换（posix: realpath；windows: GetFullPathName） */
char *vd_path_absolute(const char *path);

/* ------------------------------------------------------------------ */
/* 符号解析后端（由各平台实现）                                        */
/* ------------------------------------------------------------------ */

int  vd_sym_load(vd_debugger_t *dbg);              /* 加载符号表 */
void vd_sym_free(vd_debugger_t *dbg);
unsigned long vd_sym_lookup(const vd_debugger_t *dbg, const char *name);
int  vd_sym_by_addr(const vd_debugger_t *dbg, unsigned long rel, char *buf, size_t len);

int  vd_lines_load(vd_debugger_t *dbg);            /* 加载源码行表（可选，返回 -1 表示不支持） */
void vd_lines_free(vd_debugger_t *dbg);
int  vd_line_by_addr(const vd_debugger_t *dbg, unsigned long rel,
                     char *file, size_t file_len, int *line);
unsigned long vd_addr_by_line(const vd_debugger_t *dbg, const char *file, int line);

#endif /* VD_PLATFORM_H */
