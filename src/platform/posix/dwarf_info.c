/*
 * dwarf_info.c - DWARF 调试信息解析（基于 libdwarf）
 *
 * 主要用途：地址 <-> 源码行号映射。libdwarf 的 API 比较底层，
 * 这里把行号表一次性读入内存，便于快速查询。
 */
#include "internal.h"

#include <fcntl.h>
#include <libdwarf/libdwarf.h>
#include <libdwarf/dwarf.h>
#include <unistd.h>

static int cmp_line(const void *a, const void *b)
{
    const vd_line_entry_t *la = a, *lb = b;
    if (la->addr < lb->addr) return -1;
    if (la->addr > lb->addr) return 1;
    return 0;
}

/* 第一个编译单元的 DW_AT_comp_dir（编译目录），供相对源码路径补全 */
static char g_comp_dir[512];

const char *vd_comp_dir(void)
{
    return g_comp_dir[0] ? g_comp_dir : NULL;
}

static void read_comp_dir(Dwarf_Debug dw, Dwarf_Die cu_die)
{
    if (g_comp_dir[0]) return;   /* 多 CU 时沿用第一个；编译器通常一致 */
    Dwarf_Attribute attr = 0;
    Dwarf_Error err = 0;
    char *str = NULL;
    if (dwarf_attr(cu_die, DW_AT_comp_dir, &attr, &err) != DW_DLV_OK) return;
    if (dwarf_formstring(attr, &str, &err) == DW_DLV_OK && str) {
        snprintf(g_comp_dir, sizeof(g_comp_dir), "%s", str);
        dwarf_dealloc(dw, str, DW_DLA_STRING);
    }
    dwarf_dealloc(dw, attr, DW_DLA_ATTR);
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

    g_comp_dir[0] = '\0';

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
        read_comp_dir(dw, cu_die);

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

    /* 上界校验：行表只描述本程序的地址区间。不校验的话，libc / 栈上的
       地址会命中"最后一个 addr <= 查询值"的条目，表现为 attach 到
       usleep 里却显示源码最后一行。
       最后一条没有下一条可比，用符号表确认地址仍在某个函数内；
       没有符号表（stripped）时退化为跨度阈值。 */
    if (best + 1 < dbg->line_count) {
        if (addr >= dbg->lines[best + 1].addr) return -1;
    } else {
        char fn[256];
        int in_func = (vd_sym_by_addr(dbg, (unsigned long)addr, fn, sizeof(fn)) == 0);
        if (!in_func && addr - dbg->lines[best].addr > 1024UL * 1024UL) return -1;
    }

    snprintf(file, file_len, "%s", dbg->lines[best].file);
    *line = dbg->lines[best].line;
    return 0;
}

/*
 * 把函数入口地址推进到函数体第一行（跳过 prologue）。
 * gdb 的 "break function" 默认就做这件事：入口处帧指针尚未建立，
 * DWARF location 表达式无效，直接停在那里会读到垃圾值且调用栈错误。
 * 实现：在行号表中找到入口所在行，取其后第一个不同行的地址。
 */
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
        if (a <= entry || a - entry > 128) continue;  /* 只跳过短 prologue */
        if (dbg->lines[j].line != start_line) return a;
        if (!same_line_fallback) same_line_fallback = a;
    }
    /* 单行函数（常见于一行的 C++ 成员函数）：入口与其后第一条指令同行号，
     * 找不到“不同行”条目。编译器仍会为 prologue 结束后的首条指令生成行号条目，
     * 退而取它即可正确建立帧（gdb 断点同样落在此处）。 */
    return same_line_fallback;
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
