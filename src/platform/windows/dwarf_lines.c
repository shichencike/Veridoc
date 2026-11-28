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

/* 从 PE 头读取 ImageBase（PE32+ / PE32） */
static unsigned long long pe_image_base(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    unsigned long long base = 0;
    unsigned char dos[64];
    if (fread(dos, 1, sizeof(dos), fp) != sizeof(dos)) { fclose(fp); return 0; }
    unsigned int lfanew = dos[0x3c] | (dos[0x3d] << 8) |
                          (dos[0x3e] << 16) | ((unsigned)dos[0x3f] << 24);
    fseek(fp, lfanew, SEEK_SET);
    unsigned char nt[24];
    if (fread(nt, 1, sizeof(nt), fp) != sizeof(nt)) { fclose(fp); return 0; }
    /* nt[0..3] = "PE\0\0", nt[4..5] = Machine, nt[6..7] = NumberOfSections,
     * nt[24] 起是 OptionalHeader。这里只读 machine 判断 PE32+/PE32 */
    unsigned short machine = nt[4] | (nt[5] << 8);
    fseek(fp, lfanew + 24, SEEK_SET);   /* OptionalHeader 起点 */
    unsigned char opt[2];
    fread(opt, 1, 2, fp);
    unsigned short magic = opt[0] | (opt[1] << 8);
    if (magic == 0x20b) {  /* PE32+ */
        unsigned char b[8];
        fseek(fp, lfanew + 24 + 24, SEEK_SET);   /* ImageBase 在 +24 */
        if (fread(b, 1, 8, fp) == 8) {
            base = 0;
            for (int i = 0; i < 8; ++i) base |= (unsigned long long)b[i] << (8 * i);
        }
    } else if (magic == 0x10b) {  /* PE32 */
        unsigned char b[4];
        fseek(fp, lfanew + 24 + 28, SEEK_SET);
        if (fread(b, 1, 4, fp) == 4) {
            base = 0;
            for (int i = 0; i < 4; ++i) base |= (unsigned long long)b[i] << (8 * i);
        }
    }
    (void)machine;
    fclose(fp);
    return base;
}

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
    unsigned long long image_base = pe_image_base(dbg->path);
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

#endif /* VD_WINDOWS_WITH_DWARF */
