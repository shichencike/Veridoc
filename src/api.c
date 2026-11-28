/*
 * api.c - 公共 API 实现
 *
 * 把内部的 ptrace / ELF / DWARF 能力包装成 veridoc.h 声明的稳定接口。
 */
#include "internal.h"

#include <dis-asm.h>
#include <errno.h>
#include <inttypes.h>
#include <sys/ptrace.h>

/* ------------------------------------------------------------------ */
/* 断点公共 API                                                        */
/* ------------------------------------------------------------------ */

vd_status_t vd_break(vd_debugger_t *dbg, const char *location)
{
    if (!dbg || !location) return VD_ERR_INVAL;

    unsigned long rel = 0;
    int is_absolute = 0;  /* 用户直接给的运行时地址，不加基址 */

    /* 1. 十六进制地址（视为绝对运行时地址） */
    if (location[0] == '0' && (location[1] == 'x' || location[1] == 'X')) {
        char *end = NULL;
        rel = strtoul(location, &end, 16);
        if (end == location || *end != '\0') return VD_ERR_PARSE;
        is_absolute = 1;
    }
    /* 2. 文件:行（DWARF 相对地址） */
    else if (strchr(location, ':')) {
        char *colon = strrchr(location, ':');
        char *file = vd_xmalloc(colon - location + 1);
        memcpy(file, location, colon - location);
        file[colon - location] = '\0';
        int line = atoi(colon + 1);
        rel = vd_dwarf_line_to_addr(dbg, file, line);
        free(file);
        if (!rel) return VD_ERR_NOTFOUND;
    }
    /* 3. 函数名（符号表相对地址） */
    else {
        rel = vd_elf_lookup_symbol(dbg, location);
        if (!rel) return VD_ERR_NOTFOUND;
    }

    unsigned long runtime_addr = is_absolute ? rel : rel + dbg->load_base;
    if (vd_bp_insert(dbg, runtime_addr, location) != 0) return VD_ERR_SYSCALL;

    /* 记录相对地址，供 run 后（load_base 已知时）重新计算 */
    vd_breakpoint_t *bp = vd_bp_find_by_addr(dbg, runtime_addr);
    if (bp) bp->rel_addr = is_absolute ? 0 : rel;  /* 0 表示绝对地址，激活时不重算 */

    return VD_OK;
}

vd_status_t vd_delete_breakpoint(vd_debugger_t *dbg, int number)
{
    if (!dbg) return VD_ERR_INVAL;
    return vd_bp_remove(dbg, number) == 0 ? VD_OK : VD_ERR_NOTFOUND;
}

const vd_breakpoint_t *vd_breakpoints(const vd_debugger_t *dbg, int *count)
{
    if (!dbg) return NULL;
    if (count) *count = dbg->bp_count;
    return dbg->bps;
}

/* ------------------------------------------------------------------ */
/* 符号公共 API                                                        */
/* ------------------------------------------------------------------ */

vd_status_t vd_resolve_symbol(const vd_debugger_t *dbg, const char *name,
                              unsigned long *addr)
{
    if (!dbg || !name || !addr) return VD_ERR_INVAL;
    unsigned long a = vd_elf_lookup_symbol(dbg, name);
    if (!a) return VD_ERR_NOTFOUND;
    *addr = a;
    return VD_OK;
}

vd_status_t vd_resolve_line(const vd_debugger_t *dbg, const char *file,
                            int line, unsigned long *addr)
{
    if (!dbg || !file || line <= 0) return VD_ERR_INVAL;
    unsigned long a = vd_dwarf_line_to_addr(dbg, file, line);
    if (!a) return VD_ERR_NOTFOUND;
    if (addr) *addr = a;
    return VD_OK;
}

vd_status_t vd_addr_to_line(const vd_debugger_t *dbg, unsigned long addr,
                            char *file, size_t file_len, int *line)
{
    if (!dbg || !file || !line) return VD_ERR_INVAL;
    unsigned long rel = addr - dbg->load_base;
    return vd_dwarf_addr_to_line(dbg, rel, file, file_len, line) == 0
               ? VD_OK : VD_ERR_NOTFOUND;
}

vd_status_t vd_addr_to_func(const vd_debugger_t *dbg, unsigned long addr,
                            char *func, size_t func_len)
{
    if (!dbg || !func || func_len == 0) return VD_ERR_INVAL;
    unsigned long rel = addr - dbg->load_base;
    return vd_elf_lookup_by_addr(dbg, rel, func, func_len) == 0
               ? VD_OK : VD_ERR_NOTFOUND;
}

/* ------------------------------------------------------------------ */
/* 调用栈                                                              */
/* ------------------------------------------------------------------ */

vd_frame_t *vd_backtrace(const vd_debugger_t *dbg, int max_frames, int *count)
{
    if (!dbg || dbg->pid <= 0) { if (count) *count = 0; return NULL; }
    if (max_frames <= 0) max_frames = 32;

    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) != VD_OK) {
        if (count) *count = 0;
        return NULL;
    }

    vd_frame_t *frames = vd_xmalloc(sizeof(vd_frame_t) * max_frames);
    memset(frames, 0, sizeof(vd_frame_t) * max_frames);

    unsigned long rbp = regs.rbp;
    unsigned long rip = regs.rip;
    int n = 0;

    for (int i = 0; i < max_frames; ++i) {
        frames[i].level = i;
        frames[i].addr = rip;
        frames[i].rbp = rbp;

        unsigned long rel = rip - dbg->load_base;
        char func[256] = {0};
        if (vd_elf_lookup_by_addr(dbg, rel, func, sizeof(func)) == 0)
            frames[i].func = vd_xstrdup(func);

        char file[512] = {0};
        int line = 0;
        if (vd_dwarf_addr_to_line(dbg, rel, file, sizeof(file), &line) == 0) {
            frames[i].file = vd_xstrdup(file);
            frames[i].line = line;
        }

        /* rip 取返回地址：当前 rbp + 8 处存放的值 */
        unsigned long ret = 0;
        if (vd_read_mem(dbg, rbp + sizeof(void *), &ret, sizeof(ret)) != VD_OK)
            break;
        if (ret == 0) break;

        /* 下一帧的 rbp */
        unsigned long next_rbp = 0;
        if (vd_read_mem(dbg, rbp, &next_rbp, sizeof(next_rbp)) != VD_OK)
            break;
        if (next_rbp <= rbp) break;

        rip = ret;
        rbp = next_rbp;
        ++n;
        if (n >= max_frames) break;
    }

    if (count) *count = n;
    return frames;
}

void vd_frames_free(vd_frame_t *frames, int count)
{
    if (!frames) return;
    for (int i = 0; i < count; ++i) {
        free(frames[i].func);
        free(frames[i].file);
    }
    free(frames);
}

/* ------------------------------------------------------------------ */
/* 反汇编                                                              */
/* ------------------------------------------------------------------ */

struct vd_disasm_ctx {
    char *buf;
    size_t len;
    size_t cap;
};

/* fprintf_ftype: int (*)(void *stream, const char *fmt, ...) */
static int vd_disasm_writer(void *stream, const char *fmt, ...)
{
    struct vd_disasm_ctx *ctx = stream;
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return 0;

    if (ctx->len + n + 1 > ctx->cap) {
        size_t newcap = ctx->cap ? ctx->cap * 2 : 1024;
        while (newcap < ctx->len + n + 1) newcap *= 2;
        ctx->buf = vd_xrealloc(ctx->buf, newcap);
        ctx->cap = newcap;
    }
    memcpy(ctx->buf + ctx->len, tmp, n);
    ctx->len += n;
    ctx->buf[ctx->len] = '\0';
    return n;
}

/* fprintf_styled_ftype: int (*)(void*, enum disassembler_style, const char*, ...) */
static int vd_disasm_writer_styled(void *stream, enum disassembler_style style,
                                   const char *fmt, ...)
{
    (void)style;
    struct vd_disasm_ctx *ctx = stream;
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return 0;
    if (ctx->len + n + 1 > ctx->cap) {
        size_t newcap = ctx->cap ? ctx->cap * 2 : 1024;
        while (newcap < ctx->len + n + 1) newcap *= 2;
        ctx->buf = vd_xrealloc(ctx->buf, newcap);
        ctx->cap = newcap;
    }
    memcpy(ctx->buf + ctx->len, tmp, n);
    ctx->len += n;
    ctx->buf[ctx->len] = '\0';
    return n;
}

/* 新版签名: int (*)(bfd_vma, bfd_byte*, unsigned int, disassemble_info*) */
static int vd_disasm_read_mem(bfd_vma addr, bfd_byte *buf, unsigned int size,
                              struct disassemble_info *info)
{
    vd_debugger_t *dbg = info->application_data;
    if (vd_read_mem(dbg, (unsigned long)addr, buf, size) == VD_OK) return 0;
    return EIO;
}

static void vd_disasm_mem_error(int status, bfd_vma addr,
                                struct disassemble_info *info)
{
    (void)status; (void)addr; (void)info;
}

/* binutils 内部符号，链接 libopcodes 即可 */
extern int print_insn_i386(bfd_vma pc, struct disassemble_info *info);

vd_status_t vd_disassemble(const vd_debugger_t *dbg, unsigned long addr,
                           size_t max_bytes, char **out)
{
    if (!dbg || !out) return VD_ERR_INVAL;
    *out = NULL;
    if (max_bytes == 0) max_bytes = 32;

    struct vd_disasm_ctx ctx = {0};
    ctx.buf = vd_xmalloc(1024);
    ctx.cap = 1024;
    ctx.buf[0] = '\0';

    struct disassemble_info info;
    memset(&info, 0, sizeof(info));
    init_disassemble_info(&info, &ctx, vd_disasm_writer, vd_disasm_writer_styled);
    info.arch = bfd_arch_i386;
    info.mach = bfd_mach_x86_64;
    info.endian = BFD_ENDIAN_LITTLE;
    info.read_memory_func = vd_disasm_read_mem;
    info.memory_error_func = vd_disasm_mem_error;
    info.application_data = (void *)dbg;
    disassemble_init_for_target(&info);

    bfd_vma pc = addr;
    size_t total = 0;
    while (total < max_bytes) {
        /* 每条指令前打印地址，并单独占一行，便于人类阅读 */
        char prefix[32];
        snprintf(prefix, sizeof(prefix), "  0x%lx:  ", (unsigned long)pc);
        size_t plen = strlen(prefix);
        if (ctx.len + plen + 1 > ctx.cap) {
            size_t newcap = ctx.cap ? ctx.cap * 2 : 1024;
            while (newcap < ctx.len + plen + 1) newcap *= 2;
            ctx.buf = vd_xrealloc(ctx.buf, newcap);
            ctx.cap = newcap;
        }
        memcpy(ctx.buf + ctx.len, prefix, plen);
        ctx.len += plen;

        size_t before = ctx.len;
        int used = print_insn_i386(pc, &info);
        if (used <= 0) { ctx.len = before - plen; ctx.buf[ctx.len] = '\0'; break; }
        /* 追加换行 */
        if (ctx.len + 2 > ctx.cap) {
            ctx.cap *= 2;
            ctx.buf = vd_xrealloc(ctx.buf, ctx.cap);
        }
        ctx.buf[ctx.len++] = '\n';
        ctx.buf[ctx.len] = '\0';

        pc += used;
        total += used;
    }

    *out = ctx.buf;
    return VD_OK;
}

/* ------------------------------------------------------------------ */
/* 表达式求值                                                          */
/* ------------------------------------------------------------------ */

vd_status_t vd_eval(const vd_debugger_t *dbg, const char *expr, char **out)
{
    if (!dbg || !expr || !out) return VD_ERR_INVAL;
    *out = NULL;
    if (dbg->pid <= 0) return VD_ERR_STATE;

    char *end = NULL;

    /* 1. 十六进制整数 */
    if (expr[0] == '0' && (expr[1] == 'x' || expr[1] == 'X')) {
        unsigned long v = strtoul(expr, &end, 16);
        if (end != expr && *end == '\0') {
            char buf[64];
            snprintf(buf, sizeof(buf), "0x%lx (%lu)", v, v);
            *out = vd_xstrdup(buf);
            return VD_OK;
        }
    }

    /* 2. 寄存器名 */
    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) == VD_OK) {
#define CHECK_REG(n) if (strcmp(expr, #n) == 0) { \
        char b[64]; snprintf(b, sizeof(b), "0x%llx (%llu)", regs.n, regs.n); \
        *out = vd_xstrdup(b); return VD_OK; }
        CHECK_REG(rax); CHECK_REG(rbx); CHECK_REG(rcx); CHECK_REG(rdx);
        CHECK_REG(rsi); CHECK_REG(rdi); CHECK_REG(rbp); CHECK_REG(rsp);
        CHECK_REG(rip); CHECK_REG(r8); CHECK_REG(r9); CHECK_REG(r10);
        CHECK_REG(r11); CHECK_REG(r12); CHECK_REG(r13); CHECK_REG(r14);
        CHECK_REG(r15);
#undef CHECK_REG
    }

    /* 3. 符号地址 */
    unsigned long sym = vd_elf_lookup_symbol(dbg, expr);
    if (sym) {
        char buf[128];
        snprintf(buf, sizeof(buf), "0x%lx <%s>", sym, expr);
        *out = vd_xstrdup(buf);
        return VD_OK;
    }

    /* 4. 变量：通过 DWARF 定位栈上偏移（简化：从当前 rbp 读取） */
    /*    这里做一个保守的近似：尝试把 expr 当作 rbp 相对偏移读取。 */
    /*    完整的 DWARF 变量定位需要解析 location 表达式，留待后续增强。 */
    *out = vd_xstrdup("<无法求值：仅支持寄存器/符号/十六进制常量>");
    return VD_ERR_NOTFOUND;
}

/* ------------------------------------------------------------------ */
/* 工具 API                                                            */
/* ------------------------------------------------------------------ */

void vd_free(void *ptr) { free(ptr); }
const char *vd_version(void) { return VD_VERSION; }
