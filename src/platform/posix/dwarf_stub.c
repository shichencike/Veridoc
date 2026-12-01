/*
 * dwarf_stub.c - 无 DWARF 支持时的桩函数（Termux 精简构建）
 *
 * 当环境缺少 libdwarf 时，源码级行号功能降级为不可用，
 * 其余调试能力（断点、寄存器、反汇编、符号）保持完整。
 */
#include "internal.h"

int vd_lines_load(vd_debugger_t *dbg) { (void)dbg; return -1; }
void vd_lines_free(vd_debugger_t *dbg) { (void)dbg; }
int vd_line_by_addr(const vd_debugger_t *dbg, unsigned long rel,
                    char *file, size_t file_len, int *line)
{
    (void)dbg; (void)rel;
    if (file && file_len) file[0] = '\0';
    if (line) *line = 0;
    return -1;
}
unsigned long vd_addr_by_line(const vd_debugger_t *dbg, const char *file, int line)
{
    (void)dbg; (void)file; (void)line;
    return 0;
}
unsigned long vd_prologue_end(const vd_debugger_t *dbg, unsigned long entry)
{
    (void)dbg;
    return entry;
}
const char *vd_comp_dir(void) { return NULL; }

int  vd_vars_load(vd_debugger_t *dbg) { (void)dbg; return -1; }
void vd_vars_free(vd_debugger_t *dbg) { (void)dbg; }
