/*
 * source.c - 源码文件读取与定位（平台无关，纯标准 C）
 *
 * 调试器要展示源码，需要从文件系统读取用户的源文件。这部分不涉及
 * 被调试进程，也不依赖平台 API，因此放在公共层，Linux / Termux / Windows 共用。
 *
 * 设计要点：
 *   - 单遍顺序扫描：一次读完需要的区间，避免反复 rewind 的 O(n^2) 行为
 *   - 去掉行尾 \r\n，超长行截断
 *   - 失败统一返回负值，由调用方给出人类可读提示
 */
#include "internal.h"

#include <ctype.h>
#include <stdio.h>

#define VD_SRC_MAX_LINE 512   /* 单行显示上限，超出截断 */

/* 取路径中的文件名部分（原地返回指针，不分配内存） */
static const char *vpath_basename(const char *p)
{
    if (!p) return "";
    const char *slash = strrchr(p, '/');
#ifdef VD_WINDOWS
    const char *bslash = strrchr(p, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
#endif
    return slash ? slash + 1 : p;
}

int vd_source_total_lines(const char *path)
{
    if (!path) return -1;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    int lines = 0;
    int ch;
    int last_was_newline = 1;   /* 空文件算 0 行 */
    while ((ch = fgetc(f)) != EOF) {
        if (ch == '\n') { ++lines; last_was_newline = 1; }
        else last_was_newline = 0;
    }
    if (!last_was_newline) ++lines;   /* 末尾无换行的最后一行 */
    fclose(f);
    return lines;
}

int vd_source_read(const char *path, int first, int last,
                   char ***out_lines, int *out_count)
{
    if (!path || !out_lines || !out_count) return -1;
    *out_lines = NULL;
    *out_count = 0;

    int total = vd_source_total_lines(path);
    if (total <= 0) return -1;

    if (first < 1) first = 1;
    if (last > total) last = total;
    if (first > last) return -1;

    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    int want = last - first + 1;
    char **lines = vd_xmalloc(sizeof(char *) * (size_t)want);

    char buf[VD_SRC_MAX_LINE];
    size_t n = 0;
    int cur = 1;             /* 当前正在读的行号 */
    int got = 0;
    int ch;

    while (got < want) {
        if (cur >= first) {
            /* 读取这一行内容 */
            n = 0;
            int truncated = 0;
            while ((ch = fgetc(f)) != EOF && ch != '\n') {
                if (n + 1 < sizeof(buf)) buf[n++] = (char)ch;
                else truncated = 1;
            }
            if (n > 0 && buf[n - 1] == '\r') --n;   /* 去掉 CRLF 的 \r */
            buf[n] = '\0';
            if (truncated) {
                /* 用省略号提示被截断 */
                if (n >= 3) { buf[n - 3] = '.'; buf[n - 2] = '.'; buf[n - 1] = '.'; }
            }
            lines[got++] = vd_xstrdup(buf);
            ++cur;
            if (ch == EOF) break;   /* 文件结束 */
            continue;
        }
        /* 跳到 first 之前：只消费字符不保存 */
        if ((ch = fgetc(f)) == EOF) break;
        if (ch == '\n') ++cur;
    }

    fclose(f);

    if (got == 0) { free(lines); return -1; }
    /* 若文件在区间前就结束，收缩到实际读到的行数 */
    if (got < want)
        lines = vd_xrealloc(lines, sizeof(char *) * (size_t)got);

    *out_lines = lines;
    *out_count = got;
    return 0;
}

void vd_source_free(char **lines, int count)
{
    if (!lines) return;
    for (int i = 0; i < count; ++i) free(lines[i]);
    free(lines);
}

int vd_source_readable(const char *path)
{
    if (!path || !*path) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

/*
 * 规范化源码路径。DWARF 里的 DW_AT_name 常常是相对路径（"../lib/x.c" 或
 * "src/x.c"），直接 fopen 会因当前工作目录不同而失败。依次尝试：
 *   1. 原样（绝对路径或恰好在 cwd 下）
 *   2. DW_AT_comp_dir + 相对路径
 *   3. 行号表中与所给路径"后缀相同"的条目（文件名 + 若干级父目录）
 */
void vd_source_resolve(const vd_debugger_t *dbg, const char *in,
                       char *out, size_t out_len)
{
    if (!out || out_len == 0) return;
    out[0] = '\0';
    if (!in || !*in) return;

    if (vd_source_readable(in)) {
        snprintf(out, out_len, "%s", in);
        return;
    }

#ifndef VD_WINDOWS
    if (in[0] != '/') {
        const char *dir = vd_comp_dir();
        char joined[1024];
        if (dir && *dir) {
            snprintf(joined, sizeof(joined), "%s/%s", dir, in);
            if (vd_source_readable(joined)) {
                snprintf(out, out_len, "%s", joined);
                return;
            }
        }
    }
#else
    (void)0;   /* Windows：源码路径由 PE/DWARF 给出，暂不做编译目录补全 */
#endif

    if (!dbg) { snprintf(out, out_len, "%s", in); return; }

    /* 后缀匹配：从行号表里找文件名相同的条目，再逐级比对父目录 */
    const char *base = strrchr(in, '/');
    base = base ? base + 1 : in;
    const char *best = NULL;
    int best_score = -1;
    for (int i = 0; i < dbg->line_count; ++i) {
        const char *cand = dbg->lines[i].file;
        const char *cb = strrchr(cand, '/');
        cb = cb ? cb + 1 : cand;
        if (strcmp(cb, base) != 0) continue;
        if (!vd_source_readable(cand)) continue;

        /* 计算公共后缀段数 */
        const char *a = in + strlen(in);
        const char *b = cand + strlen(cand);
        int score = 0;
        while (a > in && b > cand) {
            const char *as = a, *bs = b;
            while (as > in && as[-1] != '/') --as;
            while (bs > cand && bs[-1] != '/') --bs;
            size_t alen = (size_t)(a - as), blen = (size_t)(b - bs);
            if (alen != blen || strncmp(as, bs, alen) != 0) break;
            ++score;
            a = as - 1;
            b = bs - 1;
            if (a < in || b < cand) break;
        }
        if (score > best_score) { best_score = score; best = cand; }
    }
    snprintf(out, out_len, "%s", best ? best : in);
}

/* ------------------------------------------------------------------ */
/* list 命令：源码定位与渲染                                            */
/* ------------------------------------------------------------------ */

#define VD_LIST_RADIUS 5   /* 默认上下各 5 行 */

/* 在行号表中查找最近的、属于 file 的行（用于“函数名/行号但文件未知”） */
static int find_line_near(const vd_debugger_t *dbg, const char *file, int hint)
{
    int best = 0, best_diff = 1 << 30;
    for (int i = 0; i < dbg->line_count; ++i) {
        if (file && strcmp(dbg->lines[i].file, file) != 0) continue;
        int d = dbg->lines[i].line - hint;
        if (d < 0) d = -d;
        if (d < best_diff) { best_diff = d; best = dbg->lines[i].line; }
    }
    return best_diff < (1 << 30) ? best : 0;
}

/* 取函数体第一行所在的 文件:行；失败返回 -1 */
static int func_first_line(const vd_debugger_t *dbg, const char *name,
                           char *file, size_t file_len, int *line)
{
    /* 先查 DWARF 函数表（有精确的 low/high 与函数名） */
    for (int i = 0; i < dbg->func_count; ++i) {
        if (dbg->funcs[i].name && strcmp(dbg->funcs[i].name, name) == 0) {
            char f[512] = {0};
            int ln = 0;
            unsigned long rel = vd_prologue_end(dbg, dbg->funcs[i].low);
            if (vd_line_by_addr(dbg, rel, f, sizeof(f), &ln) == 0 && ln > 0) {
                snprintf(file, file_len, "%s", f);
                *line = ln;
                return 0;
            }
        }
    }
    /* 退回符号表：地址 -> 行号 */
    unsigned long addr = vd_sym_lookup(dbg, name);
    if (addr) {
        char f[512] = {0};
        int ln = 0;
        unsigned long rel = vd_prologue_end(dbg, addr);
        if (vd_line_by_addr(dbg, rel, f, sizeof(f), &ln) == 0 && ln > 0) {
            snprintf(file, file_len, "%s", f);
            *line = ln;
            return 0;
        }
    }
    return -1;
}

vd_status_t vd_list_source(vd_debugger_t *dbg, const char *spec, char **out)
{
    if (!dbg || !out) return VD_ERR_INVAL;
    *out = NULL;

    char file[512] = {0};
    int center = 0;
    int radius = VD_LIST_RADIUS;

    if (!spec || !*spec) {
        /* 以当前执行位置为中心 */
        vd_regs_t regs;
        if (vd_get_regs(dbg, &regs) != VD_OK) return VD_ERR_STATE;
        int ln = 0;
        char raw[512] = {0};
        if (vd_addr_to_line(dbg, regs.rip, raw, sizeof(raw), &ln) != VD_OK || ln <= 0)
            return VD_ERR_NOTFOUND;
        vd_source_resolve(dbg, raw, file, sizeof(file));
        center = ln;
    } else if (strcmp(spec, "+") == 0 || strcmp(spec, "-") == 0) {
        /* 翻页：基于上次位置 */
        if (!dbg->list_file || dbg->list_line <= 0) return VD_ERR_STATE;
        snprintf(file, sizeof(file), "%s", dbg->list_file);
        int step = (2 * radius + 1);
        center = dbg->list_line + (spec[0] == '+' ? step : -step);
    } else if (strchr(spec, ':')) {
        /* file:line */
        const char *colon = strrchr(spec, ':');
        size_t flen = (size_t)(colon - spec);
        if (flen == 0 || flen >= sizeof(file)) return VD_ERR_PARSE;
        memcpy(file, spec, flen);
        file[flen] = '\0';
        center = atoi(colon + 1);
        if (center <= 0) return VD_ERR_PARSE;
        /* 相对路径按 DW_AT_comp_dir 补全；仍不可读则按文件名在行号表反查 */
        {
            char resolved[512];
            vd_source_resolve(dbg, file, resolved, sizeof(resolved));
            if (!vd_source_readable(resolved)) return VD_ERR_NOTFOUND;
            snprintf(file, sizeof(file), "%s", resolved);
        }
    } else if (isdigit((unsigned char)spec[0])) {
        /* 纯行号：沿用上次的文件，否则用当前停止位置的文件 */
        center = atoi(spec);
        if (center <= 0) return VD_ERR_PARSE;
        if (dbg->list_file && vd_source_readable(dbg->list_file))
            snprintf(file, sizeof(file), "%s", dbg->list_file);
        else {
            vd_regs_t regs;
            int ln = 0;
            char raw[512] = {0};
            if (vd_get_regs(dbg, &regs) == VD_OK &&
                vd_addr_to_line(dbg, regs.rip, raw, sizeof(raw), &ln) == VD_OK && ln > 0) {
                vd_source_resolve(dbg, raw, file, sizeof(file));
            } else return VD_ERR_STATE;
        }
    } else {
        /* 函数名 */
        int ln = 0;
        char raw[512] = {0};
        if (func_first_line(dbg, spec, raw, sizeof(raw), &ln) != 0)
            return VD_ERR_NOTFOUND;
        vd_source_resolve(dbg, raw, file, sizeof(file));
        center = ln;
    }

    int total = vd_source_total_lines(file);
    if (total <= 0) return VD_ERR_NOTFOUND;
    if (center < 1) center = 1;
    if (center > total) center = total;

    int first = center - radius;
    int last = center + radius;
    if (first < 1) first = 1;
    if (last > total) last = total;

    /* 当前执行行（用于 => 标记）*/
    int cur_line = 0;
    {
        vd_regs_t regs;
        char cf[512] = {0};
        int ln = 0;
        if (vd_is_running(dbg) && vd_get_regs(dbg, &regs) == VD_OK &&
            vd_addr_to_line(dbg, regs.rip, cf, sizeof(cf), &ln) == VD_OK && ln > 0) {
            if (strcmp(vpath_basename(cf), vpath_basename(file)) == 0) cur_line = ln;
        }
    }

    char **lines = NULL;
    int cnt = 0;
    if (vd_source_read(file, first, last, &lines, &cnt) != 0) return VD_ERR_NOTFOUND;

    /* 估算输出长度：每行最多 VD_SRC_MAX_LINE + 前缀 */
    size_t cap = (size_t)cnt * (VD_SRC_MAX_LINE + 32) + 128;
    char *buf = vd_xmalloc(cap);
    size_t off = 0;
    int width = 1;
    for (int v = last; v >= 10; v /= 10) ++width;

    off += (size_t)snprintf(buf + off, cap - off, "%s:%d-%d\n", file, first, last);
    for (int i = 0; i < cnt; ++i) {
        int lineno = first + i;
        const char *mark = (lineno == cur_line) ? "=>" : "  ";
        off += (size_t)snprintf(buf + off, cap - off, "%s %*d\t%s\n",
                                mark, width, lineno, lines[i]);
    }
    vd_source_free(lines, cnt);

    /* 记录翻页状态 */
    free(dbg->list_file);
    dbg->list_file = vd_xstrdup(file);
    dbg->list_line = center;

    *out = buf;
    return VD_OK;
}
