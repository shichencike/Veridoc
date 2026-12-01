/*
 * pe_info.c - Windows PE/COFF 符号解析
 *
 * 解析 PE 文件中的 COFF 符号表，提取函数符号用于按名解析断点地址。
 * PE 符号的 Value 是相对映像基址的 RVA，运行时地址 = load_base + Value。
 */
#include "internal.h"

#ifdef VD_WINDOWS

#include <windows.h>

/* 从 PE 文件读取 ImageBase（PE32+ / PE32），用于把 DWARF VA 归一化为 RVA */
static unsigned long long pe_image_base(const char *path)
{
    if (!path) return 0;
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;

    unsigned char dos[64];
    unsigned long long base = 0;
    if (fread(dos, 1, sizeof(dos), fp) != sizeof(dos)) { fclose(fp); return 0; }

    unsigned int lfanew = dos[0x3c] | (dos[0x3d] << 8) |
                          (dos[0x3e] << 16) | ((unsigned)dos[0x3f] << 24);
    fseek(fp, lfanew, SEEK_SET);

    unsigned char nt[24];
    if (fread(nt, 1, sizeof(nt), fp) != sizeof(nt)) { fclose(fp); return 0; }

    fseek(fp, lfanew + 24, SEEK_SET);   /* OptionalHeader 起点 */
    unsigned char magic_bytes[2] = {0};
    if (fread(magic_bytes, 1, 2, fp) != 2) { fclose(fp); return 0; }
    unsigned short magic = magic_bytes[0] | (magic_bytes[1] << 8);

    if (magic == 0x20b) {              /* PE32+ */
        unsigned char b[8];
        fseek(fp, lfanew + 24 + 24, SEEK_SET);
        if (fread(b, 1, 8, fp) == 8) {
            for (int i = 0; i < 8; ++i) base |= (unsigned long long)b[i] << (8 * i);
        }
    } else if (magic == 0x10b) {       /* PE32 */
        unsigned char b[4];
        fseek(fp, lfanew + 24 + 28, SEEK_SET);
        if (fread(b, 1, 4, fp) == 4) {
            for (int i = 0; i < 4; ++i) base |= (unsigned long long)b[i] << (8 * i);
        }
    }
    fclose(fp);
    return base;
}

unsigned long long vd_dwarf_addr_base(const vd_debugger_t *dbg)
{
    return dbg ? pe_image_base(dbg->path) : 0;
}

/* PE 头部辅助 */
static IMAGE_DOS_HEADER *pe_dos(unsigned char *base) { return (IMAGE_DOS_HEADER *)base; }
static IMAGE_NT_HEADERS64 *pe_nt(unsigned char *base)
{
    IMAGE_DOS_HEADER *dos = pe_dos(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    return (IMAGE_NT_HEADERS64 *)(base + dos->e_lfanew);
}

int vd_sym_load(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->path) return -1;

    HANDLE hFile = CreateFileA(dbg->path, GENERIC_READ, FILE_SHARE_READ, NULL,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return -1;

    DWORD size = GetFileSize(hFile, NULL);
    unsigned char *buf = vd_xmalloc(size);
    DWORD read = 0;
    if (!ReadFile(hFile, buf, size, &read, NULL)) { free(buf); CloseHandle(hFile); return -1; }
    CloseHandle(hFile);

    IMAGE_NT_HEADERS64 *nt = pe_nt(buf);
    if (!nt || nt->Signature != IMAGE_NT_SIGNATURE) { free(buf); return -1; }

    DWORD sym_off = nt->FileHeader.PointerToSymbolTable;
    DWORD sym_cnt = nt->FileHeader.NumberOfSymbols;
    if (sym_off == 0 || sym_cnt == 0) { free(buf); return -1; }

    /* COFF 符号在文件中，字符串表紧随其后 */
    IMAGE_SYMBOL *syms = (IMAGE_SYMBOL *)(buf + sym_off);
    char *strtab = (char *)(syms + sym_cnt);
    DWORD strtab_size = *(DWORD *)strtab;
    (void)strtab_size;

    int cap = sym_cnt < 1024 ? sym_cnt : 1024;
    dbg->symbols = vd_xmalloc(sizeof(vd_symbol_t) * cap);
    dbg->symbol_count = 0;

    for (DWORD i = 0; i < sym_cnt && dbg->symbol_count < cap; ++i) {
        IMAGE_SYMBOL *s = &syms[i];
        /* 只取函数/外部符号 */
        if (s->Type != IMAGE_SYM_DTYPE_FUNCTION) continue;
        if (s->SectionNumber <= 0) continue;

        const char *name;
        char longname[256];
        if (s->N.Name.Short != 0) {
            name = s->N.ShortName;
        } else {
            DWORD off = s->N.Name.Long;
            if (off >= 4 && off < strtab_size + 4)
                name = strtab + off;
            else
                continue;
        }
        if (!name || !*name) continue;

        snprintf(longname, sizeof(longname), "%s", name);
        dbg->symbols[dbg->symbol_count].name = vd_xstrdup(longname);
        dbg->symbols[dbg->symbol_count].value = s->Value;
        dbg->symbols[dbg->symbol_count].size = 0;
        dbg->symbols[dbg->symbol_count].type = 2;  /* STT_FUNC */
        dbg->symbols[dbg->symbol_count].binding = 1;
        ++dbg->symbol_count;
    }

    free(buf);
    return dbg->symbol_count > 0 ? 0 : -1;
}

void vd_sym_free(vd_debugger_t *dbg)
{
    for (int i = 0; i < dbg->symbol_count; ++i) free(dbg->symbols[i].name);
    free(dbg->symbols);
    dbg->symbols = NULL;
    dbg->symbol_count = 0;
}

unsigned long vd_sym_lookup(const vd_debugger_t *dbg, const char *name)
{
    /* 允许函数名前带下划线（MSVC x86 约定） */
    for (int i = 0; i < dbg->symbol_count; ++i)
        if (strcmp(dbg->symbols[i].name, name) == 0 ||
            strcmp(dbg->symbols[i].name + (dbg->symbols[i].name[0] == '_' ? 1 : 0), name) == 0)
            return dbg->symbols[i].value;
    return 0;
}

int vd_sym_query(const vd_debugger_t *dbg, const char *name,
                 unsigned long *addr, unsigned long *size, int *is_object)
{
    if (!dbg || !name) return -1;
    for (int i = 0; i < dbg->symbol_count; ++i) {
        const char *n = dbg->symbols[i].name;
        const char *bare = n + (n[0] == '_' ? 1 : 0);
        if (strcmp(n, name) != 0 && strcmp(bare, name) != 0) continue;
        if (addr) *addr = dbg->symbols[i].value;
        if (size) *size = dbg->symbols[i].size;
        if (is_object) *is_object = 0;   /* PE 导出表只收函数 */
        return 0;
    }
    return -1;
}

int vd_sym_by_addr(const vd_debugger_t *dbg, unsigned long rel, char *buf, size_t len)
{
    unsigned long best = 0;
    const char *best_name = NULL;
    for (int i = 0; i < dbg->symbol_count; ++i) {
        unsigned long v = dbg->symbols[i].value;
        if (v <= rel && v >= best) { best = v; best_name = dbg->symbols[i].name; }
    }
    if (!best_name) return -1;
    snprintf(buf, len, "%s", best_name);
    return 0;
}

/* Windows 行号与变量求值见同目录 dwarf_lines.c（可选 libdwarf）；
 * 未提供 libdwarf 时用以下 stub 降级。 */
#ifndef VD_WINDOWS_WITH_DWARF
int  vd_vars_load(vd_debugger_t *dbg) { (void)dbg; return -1; }
void vd_vars_free(vd_debugger_t *dbg) { (void)dbg; }
int vd_lines_load(vd_debugger_t *dbg) { (void)dbg; return -1; }
void vd_lines_free(vd_debugger_t *dbg) { (void)dbg; }
int vd_line_by_addr(const vd_debugger_t *dbg, unsigned long rel,
                    char *file, size_t file_len, int *line)
{
    (void)dbg; (void)rel; (void)file; (void)file_len; (void)line;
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
#endif /* !VD_WINDOWS_WITH_DWARF */

#else /* !VD_WINDOWS —— 提供 stub 以便公共层编译（理论上不会链接） */

int vd_sym_load(vd_debugger_t *dbg) { (void)dbg; return -1; }
void vd_sym_free(vd_debugger_t *dbg) { (void)dbg; }
int vd_sym_query(const vd_debugger_t *dbg, const char *name,
                 unsigned long *addr, unsigned long *size, int *is_object)
{
    (void)dbg; (void)name; (void)addr; (void)size; (void)is_object;
    return -1;
}
unsigned long vd_sym_lookup(const vd_debugger_t *dbg, const char *name) { (void)dbg; (void)name; return 0; }
int vd_sym_by_addr(const vd_debugger_t *dbg, unsigned long rel, char *buf, size_t len) { (void)dbg; (void)rel; (void)buf; (void)len; return -1; }
int vd_lines_load(vd_debugger_t *dbg) { (void)dbg; return -1; }
void vd_lines_free(vd_debugger_t *dbg) { (void)dbg; }
int vd_line_by_addr(const vd_debugger_t *dbg, unsigned long rel, char *file, size_t file_len, int *line) { (void)dbg; (void)rel; (void)file; (void)file_len; (void)line; return -1; }
unsigned long vd_addr_by_line(const vd_debugger_t *dbg, const char *file, int line) { (void)dbg; (void)file; (void)line; return 0; }
unsigned long vd_prologue_end(const vd_debugger_t *dbg, unsigned long entry) { (void)dbg; return entry; }
int  vd_vars_load(vd_debugger_t *dbg) { (void)dbg; return -1; }
void vd_vars_free(vd_debugger_t *dbg) { (void)dbg; }
unsigned long long vd_dwarf_addr_base(const vd_debugger_t *dbg) { (void)dbg; return 0; }

#endif
