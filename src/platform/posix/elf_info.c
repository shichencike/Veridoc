/*
 * elf_info.c - ELF 符号表解析（基于 libelf）
 *
 * 从 .symtab / .dynsym 中读取函数符号，用于按名解析地址和地址反查函数名。
 * 符号按地址排序，便于二分查找。
 */
#include "internal.h"

#include <fcntl.h>
#include <libelf.h>
#include <unistd.h>

static int cmp_symbol(const void *a, const void *b)
{
    const vd_symbol_t *sa = a, *sb = b;
    if (sa->value < sb->value) return -1;
    if (sa->value > sb->value) return 1;
    return 0;
}

int vd_sym_load(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->path) return -1;

    int fd = open(dbg->path, O_RDONLY);
    if (fd < 0) return -1;

    elf_version(EV_CURRENT);
    Elf *elf = elf_begin(fd, ELF_C_READ, NULL);
    if (!elf) { close(fd); return -1; }

    Elf64_Ehdr *ehdr = elf64_getehdr(elf);
    if (!ehdr) { elf_end(elf); close(fd); return -1; }

    /* ET_DYN 才是位置无关的：符号值与 DWARF 地址都是相对基址的偏移。
       ET_EXEC（如各发行版常见的 -no-pie 构建）里它们是绝对虚拟地址，
       再加映射基址会把断点算到内存映射区的深处。 */
    dbg->elf_pie = (ehdr->e_type == ET_DYN) ? 1 : 0;

    /* 遍历所有 section，寻找符号表 */
    size_t shstrndx;
    if (elf_getshdrstrndx(elf, &shstrndx) < 0) {
        elf_end(elf); close(fd); return -1;
    }

    Elf_Scn *scn = NULL;
    int count = 0;
    vd_symbol_t *syms = NULL;
    int cap = 0;

    while ((scn = elf_nextscn(elf, scn)) != NULL) {
        Elf64_Shdr *shdr = elf64_getshdr(scn);
        if (!shdr || (shdr->sh_type != SHT_SYMTAB && shdr->sh_type != SHT_DYNSYM))
            continue;

        Elf_Data *data = elf_getdata(scn, NULL);
        if (!data || data->d_size == 0) continue;

        size_t numsyms = data->d_size / sizeof(Elf64_Sym);
        Elf64_Sym *esyms = data->d_buf;

        /* 获取关联的字符串表 */
        Elf_Scn *strscn = elf_getscn(elf, shdr->sh_link);
        Elf_Data *strdata = strscn ? elf_getdata(strscn, NULL) : NULL;
        if (!strdata) continue;
        char *strtab = strdata->d_buf;

        for (size_t i = 0; i < numsyms; ++i) {
            Elf64_Sym *sym = &esyms[i];
            if (sym->st_name == 0 || sym->st_value == 0) continue;
            if (ELF64_ST_TYPE(sym->st_info) != STT_FUNC &&
                ELF64_ST_TYPE(sym->st_info) != STT_OBJECT) continue;
            if (sym->st_shndx == SHN_UNDEF) continue;

            const char *name = strtab + sym->st_name;
            if (!name || !*name) continue;

            /* 去重（同名符号保留第一个） */
            int dup = 0;
            for (int j = 0; j < count; ++j)
                if (strcmp(syms[j].name, name) == 0) { dup = 1; break; }
            if (dup) continue;

            if (count >= cap) {
                cap = cap ? cap * 2 : 128;
                syms = vd_xrealloc(syms, sizeof(vd_symbol_t) * cap);
            }
            syms[count].name = vd_xstrdup(name);
            syms[count].value = sym->st_value;
            syms[count].size = sym->st_size;
            syms[count].type = ELF64_ST_TYPE(sym->st_info);
            syms[count].binding = ELF64_ST_BIND(sym->st_info);
            ++count;
        }
    }

    qsort(syms, count, sizeof(vd_symbol_t), cmp_symbol);
    dbg->symbols = syms;
    dbg->symbol_count = count;

    elf_end(elf);
    close(fd);
    return 0;
}

void vd_sym_free(vd_debugger_t *dbg)
{
    if (!dbg) return;
    for (int i = 0; i < dbg->symbol_count; ++i) free(dbg->symbols[i].name);
    free(dbg->symbols);
    dbg->symbols = NULL;
    dbg->symbol_count = 0;
}

int vd_sym_query(const vd_debugger_t *dbg, const char *name,
                 unsigned long *addr, unsigned long *size, int *is_object)
{
    if (!dbg || !name) return -1;
    for (int i = 0; i < dbg->symbol_count; ++i) {
        if (strcmp(dbg->symbols[i].name, name) != 0) continue;
        if (addr) *addr = dbg->symbols[i].value;
        if (size) *size = dbg->symbols[i].size;
        if (is_object) *is_object = (dbg->symbols[i].type == 1);  /* STT_OBJECT */
        return 0;
    }
    return -1;
}

unsigned long vd_sym_lookup(const vd_debugger_t *dbg, const char *name)
{
    if (!dbg || !name) return 0;
    for (int i = 0; i < dbg->symbol_count; ++i) {
        if (strcmp(dbg->symbols[i].name, name) == 0)
            return dbg->symbols[i].value;
        /* C++: 用户通常输入反修饰后的名字，如 fibonacci(int) */
        char *dem = vd_demangle(dbg->symbols[i].name);
        if (dem) {
            int match = (strcmp(dem, name) == 0);
            free(dem);
            if (match) return dbg->symbols[i].value;
        }
    }
    return 0;
}

int vd_sym_by_addr(const vd_debugger_t *dbg, unsigned long addr,
                          char *buf, size_t len)
{
    if (!dbg || !buf || len == 0) return -1;
    const char *best = NULL;
    unsigned long best_val = 0;

    for (int i = 0; i < dbg->symbol_count; ++i) {
        vd_symbol_t *s = &dbg->symbols[i];
        if (s->type != STT_FUNC) continue;
        if (s->value <= addr && s->value >= best_val && addr < s->value + s->size) {
            best = s->name;
            best_val = s->value;
        }
    }
    if (!best) return -1;
    char *dem = vd_demangle(best);
    if (dem) {
        snprintf(buf, len, "%s", dem);
        free(dem);
    } else {
        snprintf(buf, len, "%s", best);
    }
    return 0;
}
