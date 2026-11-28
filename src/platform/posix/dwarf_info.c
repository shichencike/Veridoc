/*
 * dwarf_info.c - DWARF 调试信息解析（基于 libdwarf）
 *
 * 主要用途：地址 <-> 源码行号映射。libdwarf 的 API 比较底层，
 * 这里把行号表一次性读入内存，便于快速查询。
 */
#include "internal.h"

#include <fcntl.h>
#include <libdwarf/libdwarf.h>
#include <unistd.h>

static int cmp_line(const void *a, const void *b)
{
    const vd_line_entry_t *la = a, *lb = b;
    if (la->addr < lb->addr) return -1;
    if (la->addr > lb->addr) return 1;
    return 0;
}

static void add_line(vd_debugger_t *dbg, unsigned long addr, const char *file, int line)
{
    if (!file) return;
    static int cap = 0;
    if (dbg->line_count >= cap) {
        cap = cap ? cap * 2 : 256;
        dbg->lines = vd_xrealloc(dbg->lines, sizeof(vd_line_entry_t) * cap);
    }
    dbg->lines[dbg->line_count].addr = addr;
    dbg->lines[dbg->line_count].file = vd_xstrdup(file);
    dbg->lines[dbg->line_count].line = line;
    ++dbg->line_count;
}

int vd_lines_load(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->path) return -1;

    int fd = open(dbg->path, O_RDONLY);
    if (fd < 0) return -1;

    Dwarf_Debug dw;
    Dwarf_Error err = 0;
    if (dwarf_init(fd, DW_DLC_READ, NULL, NULL, &dw, &err) != DW_DLV_OK) {
        close(fd);
        return -1;
    }

    /* 遍历所有 compilation unit，读取行号表（使用经典稳定 API） */
    Dwarf_Unsigned next_cu = 0;
    while (dwarf_next_cu_header_b(dw, NULL, NULL, NULL, NULL, NULL, NULL,
                                  &next_cu, &err) == DW_DLV_OK) {
        Dwarf_Die cu_die = 0;
        if (dwarf_siblingof(dw, NULL, &cu_die, &err) != DW_DLV_OK) continue;

        Dwarf_Line *linebuf = NULL;
        Dwarf_Signed linecount = 0;
        if (dwarf_srclines(cu_die, &linebuf, &linecount, &err) == DW_DLV_OK) {
            for (Dwarf_Signed i = 0; i < linecount; ++i) {
                Dwarf_Addr addr = 0;
                Dwarf_Unsigned lno = 0;
                char *filename = NULL;
                if (dwarf_lineaddr(linebuf[i], &addr, &err) != DW_DLV_OK) continue;
                if (dwarf_lineno(linebuf[i], &lno, &err) != DW_DLV_OK) continue;
                if (dwarf_linesrc(linebuf[i], &filename, &err) != DW_DLV_OK) continue;
                if (filename && lno > 0)
                    add_line(dbg, (unsigned long)addr, filename, (int)lno);
                dwarf_dealloc(dw, filename, DW_DLA_STRING);
            }
            dwarf_srclines_dealloc(dw, linebuf, linecount);
        }

        if (cu_die) dwarf_dealloc_die(cu_die);
    }

    dwarf_finish(dw, &err);
    close(fd);

    qsort(dbg->lines, dbg->line_count, sizeof(vd_line_entry_t), cmp_line);
    return dbg->line_count > 0 ? 0 : -1;
}

void vd_lines_free(vd_debugger_t *dbg)
{
    if (!dbg) return;
    for (int i = 0; i < dbg->line_count; ++i) free(dbg->lines[i].file);
    free(dbg->lines);
    dbg->lines = NULL;
    dbg->line_count = 0;
}

int vd_line_by_addr(const vd_debugger_t *dbg, unsigned long addr,
                          char *file, size_t file_len, int *line)
{
    if (!dbg || !file || !line || dbg->line_count == 0) return -1;

    int best = -1;
    for (int i = 0; i < dbg->line_count; ++i) {
        if (dbg->lines[i].addr <= addr) best = i;
        else break;
    }
    if (best < 0) return -1;

    snprintf(file, file_len, "%s", dbg->lines[best].file);
    *line = dbg->lines[best].line;
    return 0;
}

unsigned long vd_addr_by_line(const vd_debugger_t *dbg,
                                    const char *file, int line)
{
    if (!dbg || !file || line <= 0) return 0;

    const char *base = strrchr(file, '/');
    base = base ? base + 1 : file;

    for (int i = 0; i < dbg->line_count; ++i) {
        const char *fb = strrchr(dbg->lines[i].file, '/');
        fb = fb ? fb + 1 : dbg->lines[i].file;
        if (dbg->lines[i].line == line && strcmp(fb, base) == 0)
            return dbg->lines[i].addr;
    }
    return 0;
}
