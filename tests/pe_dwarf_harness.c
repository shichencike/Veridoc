/*
 * pe_dwarf_harness.c - 在 Linux 上验证 PE 内嵌 DWARF 变量加载器
 *
 * MinGW 编译的 PE 把 DWARF 段嵌在文件里，地址是 VA（含 ImageBase）。
 * 本 harness 复用 src/platform/posix/dwarf_vars.c，提供 PE 版的
 * vd_dwarf_addr_base()，验证函数范围和变量是否被归一化为 RVA。
 *
 * 用法: harness <pe-file>
 */
#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned long long read_le(const unsigned char *p, int n)
{
    unsigned long long v = 0;
    for (int i = 0; i < n; ++i) v |= (unsigned long long)p[i] << (8 * i);
    return v;
}

/* 从 PE 头读取 ImageBase（PE32+ / PE32） */
static unsigned long long pe_image_base(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    unsigned char dos[64];
    if (fread(dos, 1, sizeof(dos), fp) != sizeof(dos)) { fclose(fp); return 0; }
    unsigned long lfanew = (unsigned long)read_le(dos + 0x3c, 4);
    fseek(fp, lfanew + 24, SEEK_SET);              /* OptionalHeader */
    unsigned char magic[2];
    if (fread(magic, 1, 2, fp) != 2) { fclose(fp); return 0; }
    unsigned short m = (unsigned short)read_le(magic, 2);
    unsigned long long base = 0;
    if (m == 0x20b) {  /* PE32+ */
        fseek(fp, lfanew + 24 + 24, SEEK_SET);
        unsigned char b[8];
        if (fread(b, 1, 8, fp) == 8) base = read_le(b, 8);
    } else if (m == 0x10b) {  /* PE32 */
        fseek(fp, lfanew + 24 + 28, SEEK_SET);
        unsigned char b[4];
        if (fread(b, 1, 4, fp) == 4) base = read_le(b, 4);
    }
    fclose(fp);
    return base;
}

/* harness 专用：为 DWARF 加载器提供 PE ImageBase */
unsigned long long vd_dwarf_addr_base(const vd_debugger_t *dbg)
{
    return dbg ? pe_image_base(dbg->path) : 0;
}

static int has_var(const vd_func_desc_t *f, const char *name)
{
    for (int i = 0; i < f->var_count; ++i)
        if (strcmp(f->vars[i].name, name) == 0) return 1;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "用法: pe_dwarf_harness <pe-file>\n"); return 2; }

    vd_debugger_t dbg;
    memset(&dbg, 0, sizeof(dbg));
    dbg.path = vd_path_absolute(argv[1]);

    unsigned long long base = vd_dwarf_addr_base(&dbg);
    printf("ImageBase = 0x%llx\n", base);
    if (!base) { fprintf(stderr, "无法解析 ImageBase\n"); return 1; }

    if (vd_vars_load(&dbg) != 0) {
        fprintf(stderr, "vd_vars_load 失败\n");
        return 1;
    }

    printf("funcs=%d cfis=%d\n", dbg.func_count, dbg.cfi_count);
    for (int i = 0; i < dbg.func_count; ++i) {
        const vd_func_desc_t *f = &dbg.funcs[i];
        if (strcmp(f->name, "factorial") != 0 && strcmp(f->name, "main") != 0)
            continue;
        printf("func %s: [0x%lx, 0x%lx) vars=%d\n",
               f->name, f->low, f->high, f->var_count);
        for (int j = 0; j < f->var_count; ++j) {
            const vd_var_desc_t *v = &f->vars[j];
            printf("  %-8s enc=%d size=%lu ops=%d scope=[0x%lx,0x%lx)\n",
                   v->name, v->encoding, v->byte_size, v->op_count,
                   v->scope_low, v->scope_high);
        }
    }

    const vd_func_desc_t *fac = NULL, *mainf = NULL;
    for (int i = 0; i < dbg.func_count; ++i) {
        if (strcmp(dbg.funcs[i].name, "factorial") == 0) fac = &dbg.funcs[i];
        if (strcmp(dbg.funcs[i].name, "main") == 0) mainf = &dbg.funcs[i];
    }
    int ok = 1;
    if (!fac || !has_var(fac, "n") || !has_var(fac, "result")) {
        fprintf(stderr, "缺少 factorial 的 n/result\n"); ok = 0;
    }
    if (!mainf || !has_var(mainf, "base")) {
        fprintf(stderr, "缺少 main 的 base\n"); ok = 0;
    }
    if (fac && (fac->low == 0 || fac->low >= 0x10000000UL)) {
        fprintf(stderr, "factorial.low 不是 RVA: 0x%lx\n", fac->low); ok = 0;
    }
    if (mainf && (mainf->low == 0 || mainf->low >= 0x10000000UL)) {
        fprintf(stderr, "main.low 不是 RVA: 0x%lx\n", mainf->low); ok = 0;
    }

    vd_vars_free(&dbg);
    free(dbg.path);
    printf("%s\n", ok ? "OK" : "FAIL");
    return ok ? 0 : 1;
}
