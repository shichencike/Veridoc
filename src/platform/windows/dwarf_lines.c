/*
 * dwarf_lines.c - Windows 下 PE 内嵌 DWARF 行号解析（可选 libdwarf）
 *
 * MinGW/MSYS2 编译的 PE 可执行文件可内嵌 DWARF 调试段（.debug_line 等）。
 * libdwarf 支持 PE/COFF 对象，本模块用 dwarf_init_path() 读取行号表，
 * 把 VA 转换为 RVA（VA - ImageBase），存入 dbg->lines，与公共 API 一致。
 *
 * 仅在定义了 VD_WINDOWS_WITH_DWARF 时编译；否则 pe_info.c 提供 stub。
 */
#include "internal.h"

#ifdef VD_WINDOWS_WITH_DWARF

#include <libdwarf/libdwarf.h>

static int cmp_line(const void *a, const void *b)
{
    const vd_line_entry_t *la = a, *lb = b;
    if (la->addr < lb->addr) return -1;
    if (la->addr > lb->addr) return 1;
    return 0;
}

static void add_line(vd_debugger_t *dbg, unsigned long rva,
                     const char *file, int line)
{
    if (!file || !line) return;
    static int cap = 0;
    if (dbg->line_count >= cap) {
        cap = cap ? cap * 2 : 256;
        dbg->lines = vd_xrealloc(dbg->lines, sizeof(vd_line_entry_t) * cap);
    }
    dbg->lines[dbg->line_count].addr = rva;
    dbg->lines[dbg->line_count].file = vd_xstrdup(file);
    dbg->lines[dbg->line_count].line = line;
    ++dbg->line_count;
}

int vd_lines_load(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->path) return -1;
    unsigned long long image_base = vd_dwarf_addr_base(dbg);
    if (!image_base) image_base = 0x140000000ULL;   /* 默认 PE32+ 基址 */

    Dwarf_Debug dw = 0;
    Dwarf_Error err = 0;
    if (dwarf_init_path(dbg->path, 0, 0, DW_DLC_READ, 0, 0, 0, &dw,
                        0, 0, 0, &err) != DW_DLV_OK)
        return -1;

    Dwarf_Unsigned next_cu = 0;
    while (dwarf_next_cu_header_b(dw, 0, 0, 0, 0, 0, 0, &next_cu, &err)
           == DW_DLV_OK) {
        Dwarf_Die cu_die = 0;
        if (dwarf_siblingof(dw, NULL, &cu_die, &err) != DW_DLV_OK) continue;

        Dwarf_Line *lines = NULL;
        Dwarf_Signed count = 0;
        if (dwarf_srclines(cu_die, &lines, &count, &err) == DW_DLV_OK) {
            for (Dwarf_Signed i = 0; i < count; ++i) {
                Dwarf_Addr addr = 0;
                Dwarf_Unsigned lno = 0;
                char *filename = NULL;
                if (dwarf_lineaddr(lines[i], &addr, &err) != DW_DLV_OK) continue;
                if (dwarf_lineno(lines[i], &lno, &err) != DW_DLV_OK) continue;
                if (dwarf_linesrc(lines[i], &filename, &err) != DW_DLV_OK) continue;
                if (filename && lno > 0 && addr >= image_base)
                    add_line(dbg, (unsigned long)(addr - image_base),
                             filename, (int)lno);
                if (filename) dwarf_dealloc(dw, filename, DW_DLA_STRING);
            }
            dwarf_srclines_dealloc(dw, lines, count);
        }
        if (cu_die) dwarf_dealloc_die(cu_die);
    }

    dwarf_finish(dw, &err);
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

int vd_line_by_addr(const vd_debugger_t *dbg, unsigned long rel,
                    char *file, size_t file_len, int *line)
{
    if (!dbg || !file || !line || dbg->line_count == 0) return -1;
    int best = -1;
    for (int i = 0; i < dbg->line_count; ++i) {
        if (dbg->lines[i].addr <= rel) best = i;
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
    if (!base) base = strrchr(file, '\\');
    base = base ? base + 1 : file;
    for (int i = 0; i < dbg->line_count; ++i) {
        const char *fb = strrchr(dbg->lines[i].file, '/');
        if (!fb) fb = strrchr(dbg->lines[i].file, '\\');
        fb = fb ? fb + 1 : dbg->lines[i].file;
        if (dbg->lines[i].line == line && strcmp(fb, base) == 0)
            return dbg->lines[i].addr;
    }
    return 0;
}

unsigned long vd_prologue_end(const vd_debugger_t *dbg, unsigned long entry)
{
    if (!dbg || dbg->line_count == 0) return entry;
    int i = 0;
    while (i < dbg->line_count && dbg->lines[i].addr < entry) ++i;
    if (i >= dbg->line_count) return entry;
    int start_line = dbg->lines[i].line;
    unsigned long same_line_fallback = 0;
    for (int j = i + 1; j < dbg->line_count; ++j) {
        unsigned long a = dbg->lines[j].addr;
        if (a <= entry || a - entry > 128) continue;
        if (dbg->lines[j].line != start_line) return a;
        if (!same_line_fallback) same_line_fallback = a;
    }
    /* 单行函数退而取入口后的第一个行号条目，与 POSIX 端行为一致 */
    return same_line_fallback;
}

#endif /* VD_WINDOWS_WITH_DWARF */
