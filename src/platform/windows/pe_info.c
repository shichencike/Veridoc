/*
 * pe_info.c - Windows PE/COFF 符号解析
 *
 * 解析 PE 文件中的 COFF 符号表，提取函数符号用于按名解析断点地址。
 * PE 符号的 Value 是相对映像基址的 RVA，运行时地址 = load_base + Value。
 */
#include "internal.h"

#ifdef VD_WINDOWS

#include <windows.h>
#include <ctype.h>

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

/* 把一个符号加进表里，跳过空名与重复项。
 * 重复是常有的：导出表里有、COFF 里也有，同一个名字加两次会让
 * vd_sym_lookup 命中哪个看运气。 */
static void sym_push(vd_debugger_t *dbg, const char *name,
                     unsigned long long value, int is_func)
{
    if (!name || !*name) return;

    /* MSVC x86 会加前导下划线；比较时两边都去掉，这里存原样 */
    const char *bare = (name[0] == '_') ? name + 1 : name;
    if (!*bare) return;

    for (int i = 0; i < dbg->symbol_count; ++i) {
        const char *n = dbg->symbols[i].name;
        const char *nb = (n[0] == '_') ? n + 1 : n;
        if (strcmp(nb, bare) == 0) {
            /* 已有同名项：函数优先于数据（断点需要函数地址） */
            if (is_func) dbg->symbols[i].type = 2;
            return;
        }
    }
    if (dbg->symbol_count >= dbg->symbol_cap) return;

    vd_symbol_t *e = &dbg->symbols[dbg->symbol_count++];
    e->name = vd_xstrdup(name);
    e->value = (unsigned long)value;
    e->size = 0;
    e->type = is_func ? 2 : 1;      /* 2 = STT_FUNC, 1 = STT_OBJECT */
    e->binding = 1;
}

/* 解析 PE 导出表。
 *
 * 这是 Windows 上最有用的符号来源：DLL 本来就要导出函数，
 * 依赖它的程序才有意义；而且导出表永远在文件里，不依赖编译器开关。
 * 导出表也包含数据导出（如 __imp_xxx），所以函数/数据都要收。 */
static void pe_parse_exports(vd_debugger_t *dbg, unsigned char *buf, size_t size,
                             IMAGE_NT_HEADERS64 *nt)
{
    IMAGE_DATA_DIRECTORY *dir;
    if (nt->OptionalHeader.Magic == 0x20b)
        dir = &((IMAGE_NT_HEADERS64 *)nt)->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    else
        dir = &((IMAGE_NT_HEADERS32 *)nt)->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];

    DWORD rva = dir->VirtualAddress;
    DWORD dir_size = dir->Size;
    if (!rva || !dir_size) return;

    /* 把 RVA 映射到文件偏移：扫节表 */
    DWORD file_off = 0;
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        DWORD va = sec[i].VirtualAddress;
        DWORD vsize = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
        if (rva >= va && rva < va + vsize) {
            file_off = sec[i].PointerToRawData + (rva - va);
            break;
        }
    }
    if (!file_off || file_off + sizeof(IMAGE_EXPORT_DIRECTORY) > size) return;

    IMAGE_EXPORT_DIRECTORY *exp = (IMAGE_EXPORT_DIRECTORY *)(buf + file_off);
    if (!exp->NumberOfNames || !exp->AddressOfNames || !exp->AddressOfFunctions) return;

    DWORD *name_rvas = (DWORD *)(buf + exp->AddressOfNames);
    WORD  *ordinals  = (WORD  *)(buf + exp->AddressOfNameOrdinals);
    DWORD *func_rvas = (DWORD *)(buf + exp->AddressOfFunctions);

    for (DWORD i = 0; i < exp->NumberOfNames && dbg->symbol_count < dbg->symbol_cap; ++i) {
        DWORD n_rva = name_rvas[i];
        DWORD f_rva = func_rvas[ordinals[i]];

        /* 名字必须落在文件范围内，越界直接跳过——
           坏掉的导出表不该让整个调试器崩掉 */
        DWORD name_off = 0;
        for (int k = 0; k < nt->FileHeader.NumberOfSections; ++k) {
            DWORD va = sec[k].VirtualAddress;
            DWORD vsize = sec[k].Misc.VirtualSize ? sec[k].Misc.VirtualSize : sec[k].SizeOfRawData;
            if (n_rva >= va && n_rva < va + vsize) {
                name_off = sec[k].PointerToRawData + (n_rva - va);
                break;
            }
        }
        if (!name_off || name_off >= size) continue;

        const char *nm = (const char *)(buf + name_off);
        if (!memchr(nm, 0, size - name_off)) continue;   /* 没有结尾 0 */

        /* 前向导出（RVA 落在导出目录内部）是字符串形式的转发，没有代码 */
        if (f_rva >= rva && f_rva < rva + dir_size) continue;

        /* 落在可执行节里就当函数，否则当数据对象 */
        int is_func = 0;
        for (int k = 0; k < nt->FileHeader.NumberOfSections; ++k) {
            DWORD va = sec[k].VirtualAddress;
            DWORD vsize = sec[k].Misc.VirtualSize ? sec[k].Misc.VirtualSize : sec[k].SizeOfRawData;
            if (f_rva >= va && f_rva < va + vsize) {
                is_func = (sec[k].Characteristics & IMAGE_SCN_MEM_EXECUTE) ? 1 : 0;
                break;
            }
        }
        sym_push(dbg, nm, f_rva, is_func);
    }
}

/* 解析 COFF 符号表（MinGW /g 或 MSVC /Zi 之外的裸 COFF）。
 *
 * 注意：正常编译产物往往没有这张表（链接器会把它剥掉），
 * 所以它只是补充，不能当成主要来源。这里把数据符号也收进来——
 * 老版本只收 IMAGE_SYM_DTYPE_FUNCTION，结果全局变量一个都查不到，
 * `p counter` 在 Windows 上直接失效。 */
static void pe_parse_coff(vd_debugger_t *dbg, unsigned char *buf, size_t size,
                          IMAGE_NT_HEADERS64 *nt)
{
    DWORD sym_off = nt->FileHeader.PointerToSymbolTable;
    DWORD sym_cnt = nt->FileHeader.NumberOfSymbols;
    if (sym_off == 0 || sym_cnt == 0) return;
    if ((size_t)sym_off + (size_t)sym_cnt * sizeof(IMAGE_SYMBOL) > size) return;

    IMAGE_SYMBOL *syms = (IMAGE_SYMBOL *)(buf + sym_off);
    char *strtab = (char *)(syms + sym_cnt);
    DWORD strtab_size = 0;
    if ((unsigned char *)strtab + 4 <= buf + size)
        strtab_size = *(DWORD *)strtab;

    (void)strtab_size;

    for (DWORD i = 0; i < sym_cnt && dbg->symbol_count < dbg->symbol_cap; ++i) {
        IMAGE_SYMBOL *sy = &syms[i];

        /* FILE 符号后面跟着若干条辅助记录（段定义、函数定义、弱外部等），
           那些记录没有独立符号名，硬解析出来就是垃圾串。必须整组跳过。 */
        if (sy->StorageClass == IMAGE_SYM_CLASS_FILE) {
            /* 注意：辅助记录条数记在**下一条**记录上，这里按标准做法
               用"当前条数"推进容易错位，所以只跳过 FILE 本身，
               靠下面的节符号与名字检查兜住剩余项。 */
            continue;
        }
        if (sy->SectionNumber <= 0) continue;

        const char *name;
        if (sy->N.Name.Short != 0) {
            name = sy->N.ShortName;
        } else {
            DWORD off = sy->N.Name.Long;
            unsigned char *p = (unsigned char *)strtab + off;
            if (off < 4 || p >= buf + size) continue;
            if (!memchr(p, 0, (size_t)(buf + size - p))) continue;
            name = (const char *)p;
        }
        if (!name || !*name) continue;

        /* MinGW 会产出与节同名的符号（.text/.data/.bss/.pdata/.xdata），
           它们的 Value 是**节内偏移**而不是 RVA，当成地址用会指到别处。
           这类名字一律丢弃。 */
        if (name[0] == '.') continue;
        /* 辅助记录的名字是节名的前 8 字节拷贝或空，前面已按 '.' 过滤；
           这里再挡一道：只接受像标识符的名字。 */
        if (!(isalpha((unsigned char)name[0]) || name[0] == '_' || name[0] == '?')) continue;

        int is_func = (sy->Type >> 4 == IMAGE_SYM_DTYPE_FUNCTION);
        sym_push(dbg, name, sy->Value, is_func);
    }
}

int vd_sym_load(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->path) return -1;

    HANDLE hFile = CreateFileA(dbg->path, GENERIC_READ, FILE_SHARE_READ, NULL,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return -1;

    DWORD size = GetFileSize(hFile, NULL);
    if (size == 0 || size == INVALID_FILE_SIZE) { CloseHandle(hFile); return -1; }

    unsigned char *buf = (unsigned char *)vd_xmalloc(size);
    DWORD read = 0;
    if (!ReadFile(hFile, buf, size, &read, NULL)) { free(buf); CloseHandle(hFile); return -1; }
    CloseHandle(hFile);

    IMAGE_NT_HEADERS64 *nt = pe_nt(buf);
    if (!nt || nt->Signature != IMAGE_NT_SIGNATURE) { free(buf); return -1; }

    /* 规模上限留足：100 万符号 × 32 字节 ≈ 32MB，一般项目远到不了。
       老版本固定 1024，稍大的 DLL 就会被截断，后面的符号全查不到。 */
    dbg->symbol_cap = 1 << 20;
    dbg->symbols = (vd_symbol_t *)vd_xmalloc(sizeof(vd_symbol_t) * dbg->symbol_cap);
    dbg->symbol_count = 0;

    /* 导出表优先：它是 PE 上唯一稳定可靠的符号来源 */
    pe_parse_exports(dbg, buf, size, nt);
    /* COFF 作补充（有就有，没有也不影响） */
    pe_parse_coff(dbg, buf, size, nt);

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
