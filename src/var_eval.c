/*
 * var_eval.c - DWARF 变量求值（公共层，三平台共用）
 *
 * 输入是后端在加载阶段解码缓存的纯数据（函数/变量/CFA 规则），
 * 运行时按当前 PC 定位函数与变量，执行 DWARF location 表达式栈，
 * 从被调试进程读取内存，并按 DWARF 类型编码格式化输出。
 */
#include "internal.h"

#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <ctype.h>

#define VD_STACK_MAX 64

/* DWARF x86-64 寄存器号 -> vd_regs_t 字段 */
static int reg_value(const vd_regs_t *r, int dwarf_reg, unsigned long long *out)
{
    switch (dwarf_reg) {
    case 0:  *out = r->rax; return 0;
    case 1:  *out = r->rdx; return 0;
    case 2:  *out = r->rcx; return 0;
    case 3:  *out = r->rbx; return 0;
    case 4:  *out = r->rsi; return 0;
    case 5:  *out = r->rdi; return 0;
    case 6:  *out = r->rbp; return 0;
    case 7:  *out = r->rsp; return 0;
    case 8:  *out = r->r8;  return 0;
    case 9:  *out = r->r9;  return 0;
    case 10: *out = r->r10; return 0;
    case 11: *out = r->r11; return 0;
    case 12: *out = r->r12; return 0;
    case 13: *out = r->r13; return 0;
    case 14: *out = r->r14; return 0;
    case 15: *out = r->r15; return 0;
    case 16: *out = r->rip; return 0;
    default: return -1;
    }
}

/* 按名字查 x86-64 通用寄存器（表达式中的 rax/rip 等） */
static int reg_by_name(const vd_regs_t *r, const char *name, unsigned long long *out)
{
#define R(n) if (strcmp(name, #n) == 0) { *out = r->n; return 0; }
    R(rax) R(rbx) R(rcx) R(rdx) R(rsi) R(rdi) R(rbp) R(rsp) R(rip)
    R(r8) R(r9) R(r10) R(r11) R(r12) R(r13) R(r14) R(r15)
#undef R
    return -1;
}

/* ---- CFI 解释器所需的 LEB128 解码 ---- */
static unsigned long long cfi_uleb(const unsigned char *p, size_t len, size_t *i)
{
    unsigned long long v = 0;
    int shift = 0;
    while (*i < len && shift < 64) {
        unsigned char b = p[(*i)++];
        v |= (unsigned long long)(b & 0x7f) << shift;
        if (!(b & 0x80)) break;
        shift += 7;
    }
    return v;
}

static long long cfi_sleb(const unsigned char *p, size_t len, size_t *i)
{
    unsigned long long v = 0;
    int shift = 0;
    unsigned char b = 0;
    while (*i < len && shift < 64) {
        b = p[(*i)++];
        v |= (unsigned long long)(b & 0x7f) << shift;
        shift += 7;
        if (!(b & 0x80)) break;
    }
    if (shift < 64 && (b & 0x40)) v |= ~0ULL << shift;
    return (long long)v;
}

/* CFA 规则状态 */
typedef struct {
    int reg;             /* CFA 基址寄存器（DWARF 编号） */
    long long offset;    /* CFA 偏移 */
} cfa_state_t;

/* 解释一段 CFI 指令流，推进 loc，更新 state；当 loc 超过 target 时停止 */
static void run_cfi(const unsigned char *ops, size_t len, unsigned long *loc,
                    unsigned long target, unsigned code_align, long data_align,
                    cfa_state_t *st)
{
    size_t i = 0;
    while (i < len && *loc <= target) {
        unsigned char op = ops[i++];
        unsigned char ext = op & 0xc0;
        unsigned char low = op & 0x3f;

        if (ext == VD_CFA_advance_loc) {
            *loc += low * code_align;
        } else if (ext == VD_CFA_offset) {
            cfi_uleb(ops, len, &i);   /* 寄存器值规则，CFA 计算不需要 */
        } else if (ext == VD_CFA_restore) {
            /* 恢复初始规则：CFI 解释器简化处理，CFA 规则不受影响 */
        } else {
            switch (op) {
            case VD_CFA_set_loc:
                *loc = (unsigned long)cfi_uleb(ops, len, &i);
                break;
            case VD_CFA_advance_loc1:
                if (i < len) *loc += ops[i++] * code_align;
                break;
            case VD_CFA_advance_loc2:
                if (i + 2 <= len) {
                    unsigned v = ops[i] | ((unsigned)ops[i+1] << 8);
                    i += 2; *loc += v * code_align;
                }
                break;
            case VD_CFA_advance_loc4:
                if (i + 4 <= len) {
                    unsigned v = 0;
                    for (int k = 0; k < 4; ++k) v |= (unsigned)ops[i+k] << (8*k);
                    i += 4; *loc += v * code_align;
                }
                break;
            case VD_CFA_def_cfa: {
                unsigned long long r = cfi_uleb(ops, len, &i);
                unsigned long long o = cfi_uleb(ops, len, &i);
                st->reg = (int)r; st->offset = (long long)o;
                break;
            }
            case VD_CFA_def_cfa_sf: {
                unsigned long long r = cfi_uleb(ops, len, &i);
                long long o = cfi_sleb(ops, len, &i);
                st->reg = (int)r; st->offset = o * data_align;
                break;
            }
            case VD_CFA_def_cfa_register:
                st->reg = (int)cfi_uleb(ops, len, &i);
                break;
            case VD_CFA_def_cfa_offset:
                st->offset = (long long)cfi_uleb(ops, len, &i);
                break;
            case VD_CFA_def_cfa_offset_sf:
                st->offset = cfi_sleb(ops, len, &i) * data_align;
                break;
            case VD_CFA_remember_state:
            case VD_CFA_restore_state:
                break;   /* 寄存器规则快照，CFA 计算不依赖 */
            case VD_CFA_offset_extended:
                cfi_uleb(ops, len, &i);   /* reg */
                cfi_uleb(ops, len, &i);   /* offset */
                break;
            case VD_CFA_restore_extended:
                cfi_uleb(ops, len, &i);   /* reg */
                break;
            default:
                /* 未知指令：无法安全跳过，停止解释 */
                i = len;
                break;
            }
        }
    }
}

/* 根据相对 PC 用 CFI 解释出 CFA：CFA = 寄存器值 + 偏移 */
unsigned long long vd_compute_cfa(const vd_debugger_t *dbg, const vd_regs_t *regs,
                                  unsigned long rel_pc)
{
    for (int i = 0; i < dbg->cfi_count; ++i) {
        vd_cfi_t *c = &dbg->cfis[i];
        if (rel_pc < c->low_pc || rel_pc >= c->high_pc) continue;

        cfa_state_t st = {6, 16};   /* 默认 x86-64 标准帧 rbp+16 */
        unsigned long loc = c->low_pc;
        /* 先执行 CIE 初始指令建立初始规则 */
        if (c->init_ops && c->init_len)
            run_cfi(c->init_ops, c->init_len, &loc, c->low_pc,
                    c->code_align, c->data_align, &st);
        /* 再执行 FDE 指令，推进到 rel_pc */
        if (c->fde_ops && c->fde_len)
            run_cfi(c->fde_ops, c->fde_len, &loc, rel_pc,
                    c->code_align, c->data_align, &st);

        unsigned long long rv = 0;
        if (reg_value(regs, st.reg, &rv) == 0)
            return (unsigned long long)((long long)rv + st.offset);
    }
    /* 未找到 CFI：退回 x86-64 标准帧 */
    return regs->rbp + 16;
}

/* 按当前相对 PC 找包含它的函数 */
static vd_func_desc_t *find_func(vd_debugger_t *dbg, unsigned long rel_pc)
{
    vd_func_desc_t *best = NULL;
    for (int i = 0; i < dbg->func_count; ++i) {
        vd_func_desc_t *f = &dbg->funcs[i];
        if (rel_pc >= f->low && rel_pc < f->high) {
            if (!best || (f->high - f->low) < (best->high - best->low))
                best = f;   /* 取最内层/最小的函数 */
        }
    }
    return best;
}

/* 在函数内按名字找变量（优先匹配当前作用域） */
static vd_var_desc_t *find_var(vd_func_desc_t *f, const char *name,
                               unsigned long rel_pc)
{
    vd_var_desc_t *fallback = NULL;
    for (int i = 0; i < f->var_count; ++i) {
        vd_var_desc_t *v = &f->vars[i];
        if (strcmp(v->name, name) != 0) continue;
        if (v->scope_low == 0 && v->scope_high == 0) {
            if (!fallback) fallback = v;
            continue;
        }
        if (rel_pc >= v->scope_low && rel_pc < v->scope_high)
            return v;
        if (!fallback) fallback = v;
    }
    return fallback;
}

/* 从进程内存按字节数与编码读出一个整数（小端） */
static unsigned long long read_int(const vd_debugger_t *dbg,
                                   unsigned long long addr, size_t sz, int sgn)
{
    unsigned char buf[16] = {0};
    if (sz == 0 || sz > sizeof(buf)) return 0;
    if (vd_read_mem(dbg, addr, buf, sz) != VD_OK) return 0;

    unsigned long long u = 0;
    for (size_t i = 0; i < sz; ++i) u |= (unsigned long long)buf[i] << (8 * i);
    if (!sgn) return u;
    if (sz < 8) {
        unsigned long long mask = (1ULL << (sz * 8)) - 1;
        if (u & (1ULL << (sz * 8 - 1))) u |= ~mask;   /* 符号扩展 */
    }
    return u;
}

/* 从位域存储单元提取指定位段。unit_addr 是存储单元首字节地址，
 * bit_offset 为从该单元最低位算起的位偏移（DWARF DW_AT_data_bit_offset）。
 * 返回已符号扩展（若 signed）或零扩展的值。 */
static unsigned long long read_bitfield(const vd_debugger_t *dbg,
                                        unsigned long long unit_addr,
                                        unsigned bit_offset, unsigned bit_size,
                                        int signed_field)
{
    if (bit_size == 0 || bit_size > 64) return 0;
    /* 一次最多读 8 字节覆盖位域（位域不跨 8 字节边界，C 标准保证在存储类型内） */
    unsigned char raw[8] = {0};
    size_t need = (bit_offset + bit_size + 7) / 8;
    if (need == 0) need = 1;
    if (need > sizeof(raw)) need = sizeof(raw);
    if (vd_read_mem(dbg, unit_addr, raw, need) != VD_OK) return 0;
    unsigned long long word = 0;
    for (size_t i = 0; i < need; ++i) word |= (unsigned long long)raw[i] << (8 * i);

    unsigned long long val = (word >> bit_offset) & ((bit_size == 64) ? ~0ULL
                                                     : ((1ULL << bit_size) - 1));
    if (signed_field && bit_size < 64 && (val & (1ULL << (bit_size - 1))))
        val |= ~((1ULL << bit_size) - 1);   /* 符号扩展 */
    return val;
}

/* 把值写入位域存储单元（读-改-写，保留其它位）。 */
static int write_bitfield(vd_debugger_t *dbg, unsigned long long unit_addr,
                          unsigned bit_offset, unsigned bit_size,
                          unsigned long long val)
{
    if (bit_size == 0 || bit_size > 64) return -1;
    size_t need = (bit_offset + bit_size + 7) / 8;
    if (need == 0) need = 1;
    if (need > 8) need = 8;
    unsigned char raw[8] = {0};
    if (vd_read_mem(dbg, unit_addr, raw, need) != VD_OK) return -1;
    unsigned long long word = 0;
    for (size_t i = 0; i < need; ++i) word |= (unsigned long long)raw[i] << (8 * i);

    unsigned long long mask = (bit_size == 64) ? ~0ULL : ((1ULL << bit_size) - 1);
    word = (word & ~(mask << bit_offset)) | ((val & mask) << bit_offset);
    for (size_t i = 0; i < need; ++i) raw[i] = (unsigned char)(word >> (8 * i));
    return vd_write_mem(dbg, unit_addr, raw, need) == VD_OK ? 0 : -1;
}

/* 执行 location 表达式，输出结果描述 */
typedef struct {
    int has_result;
    int is_value;           /* 栈顶直接是值（VD_OP_stack_value），否则是地址 */
    unsigned long long value;
} eval_result_t;

static int eval_expr(const vd_debugger_t *dbg, const vd_regs_t *regs,
                     const vd_var_desc_t *var, unsigned long rel_pc,
                     eval_result_t *res)
{
    unsigned long long stack[VD_STACK_MAX];
    int sp = 0;
    unsigned long long cfa = vd_compute_cfa(dbg, regs, rel_pc);
    memset(res, 0, sizeof(*res));

#define PUSH(v) do { if (sp < VD_STACK_MAX) stack[sp++] = (unsigned long long)(v); } while (0)
#define POP(v)  do { if (sp <= 0) return -1; (v) = stack[--sp]; } while (0)

    for (int i = 0; i < var->op_count; ++i) {
        unsigned char op = var->ops[i].op;
        long long num = var->ops[i].num;

        if (op >= VD_OP_lit0 && op <= VD_OP_lit31) {
            PUSH(op - VD_OP_lit0);
        } else if (op >= VD_OP_reg0 && op <= VD_OP_reg31) {
            unsigned long long rv = 0;
            if (reg_value(regs, op - VD_OP_reg0, &rv) != 0) return -1;
            res->has_result = 1;
            res->is_value = 1;
            res->value = rv;
            return 0;   /* 寄存器位置直接结束 */
        } else if (op >= VD_OP_breg0 && op <= VD_OP_breg31) {
            unsigned long long rv = 0;
            if (reg_value(regs, op - VD_OP_breg0, &rv) != 0) return -1;
            PUSH((long long)rv + num);
        } else {
            switch (op) {
            case VD_OP_addr:
                PUSH((unsigned long long)num + dbg->load_base);
                break;
            case VD_OP_call_frame_cfa:
                PUSH(cfa);
                break;
            case VD_OP_fbreg:
                PUSH(cfa + num);
                break;
            case VD_OP_const1u: case VD_OP_const2u: case VD_OP_const4u:
            case VD_OP_const8u: case VD_OP_constu:
            case VD_OP_plus_uconst:
                PUSH(num);
                break;
            case VD_OP_const1s: case VD_OP_const2s: case VD_OP_const4s:
            case VD_OP_const8s: case VD_OP_consts:
                PUSH(num);
                break;
            case VD_OP_deref: {
                unsigned long long a; POP(a);
                PUSH(read_int(dbg, a, sizeof(void *), 0));
                break;
            }
            case VD_OP_deref_size: {
                unsigned long long a; POP(a);
                PUSH(read_int(dbg, a, (size_t)num, 0));
                break;
            }
            case VD_OP_plus: {
                unsigned long long b, a; POP(b); POP(a); PUSH(a + b); break;
            }
            case VD_OP_minus: {
                unsigned long long b, a; POP(b); POP(a); PUSH(a - b); break;
            }
            case VD_OP_mul: {
                unsigned long long b, a; POP(b); POP(a); PUSH(a * b); break;
            }
            case VD_OP_neg: {
                unsigned long long a; POP(a); PUSH(0 - a); break;
            }
            case VD_OP_stack_value:
                res->is_value = 1;
                break;
            default:
                /* 暂不支持的操作码 */
                return -1;
            }
        }
    }

    if (sp <= 0) return -1;
    res->has_result = 1;
    res->value = stack[sp - 1];
    return 0;

#undef PUSH
#undef POP
}

/* 按类型编码把原始值格式化为字符串 */
static char *format_value(int encoding, unsigned long byte_size,
                          unsigned long long raw)
{
    char buf[128];
    switch (encoding) {
    case VD_ATE_signed:
    case VD_ATE_signed_char:
        if (byte_size == 8) snprintf(buf, sizeof(buf), "%lld", (long long)raw);
        else snprintf(buf, sizeof(buf), "%lld", (long long)(int)raw);
        break;
    case VD_ATE_unsigned:
    case VD_ATE_unsigned_char:
    case VD_ATE_boolean:
        if (byte_size == 8) snprintf(buf, sizeof(buf), "%llu", raw);
        else snprintf(buf, sizeof(buf), "%llu", raw & ((1ULL << (byte_size * 8)) - 1));
        break;
    case VD_ATE_address:
        snprintf(buf, sizeof(buf), "0x%llx", raw);
        break;
    case VD_ATE_float:
        if (byte_size == 8) {
            double d;
            memcpy(&d, &raw, sizeof(d));
            snprintf(buf, sizeof(buf), "%g", d);
        } else {
            float f;
            unsigned int u = (unsigned int)raw;
            memcpy(&f, &u, sizeof(f));
            snprintf(buf, sizeof(buf), "%g", (double)f);
        }
        break;
    default:
        /* 未知/复合类型：按字节数给出整数与十六进制 */
        if (byte_size == 8)
            snprintf(buf, sizeof(buf), "0x%llx (%lld)", raw, (long long)raw);
        else
            snprintf(buf, sizeof(buf), "0x%llx", raw);
        break;
    }
    return vd_xstrdup(buf);
}

/* 前向声明：map 的键值格式化会递归调用聚合摘要 */
static char *format_aggregate(const vd_debugger_t *dbg, unsigned long long base,
                              const vd_type_desc_t *td, int depth);

/* 取当前选中帧的求值上下文：寄存器、相对 PC、所在函数 */
static int frame_context(const vd_debugger_t *dbg, vd_regs_t *regs,
                         unsigned long *rel_pc, vd_func_desc_t **out_func)
{
    if (dbg->frame_regs_valid) {
        *regs = dbg->frame_regs;
    } else if (vd_get_regs(dbg, regs) != VD_OK) {
        return -1;
    }
    *rel_pc = (unsigned long)(regs->rip - dbg->load_base);
    *out_func = find_func((vd_debugger_t *)dbg, *rel_pc);
    return *out_func ? 0 : -1;
}

/* 分离 "obj.field" / "ptr->field" / "arr[i]" -> base，返回剩余路径；
 * arrow 标记开头是指针解引用（->），[ 由路径解析器单独处理。 */
static const char *split_path(const char *expr, char *base, size_t base_len,
                              int *arrow)
{
    *arrow = 0;
    const char *dot = strchr(expr, '.');
    const char *ptr = strstr(expr, "->");
    const char *brk = strchr(expr, '[');
    const char *sep = dot;
    int skip = 1;               /* '.' 跳过 1 字符 */
    if (ptr && (!sep || ptr < sep)) { sep = ptr; *arrow = 1; skip = 2; }
    /* '[' 必须保留给路径解析器，因此 skip=0 */
    if (brk && (!sep || brk < sep)) { sep = brk; *arrow = 0; skip = 0; }
    size_t n = sep ? (size_t)(sep - expr) : strlen(expr);
    if (n >= base_len) n = base_len - 1;
    memcpy(base, expr, n);
    base[n] = '\0';
    return sep ? sep + skip : NULL;
}

/* 从给定类型出发解析一段路径，支持 .field、->field 与 [index]（数组或指针索引）。
 * 开头的解引用已在调用方完成；type 是初始类型，nested 返回路径末端的类型。 */
/* 路径解析结果：普通成员用 offset+encoding+byte_size；位域用 bit_size/bit_offset。 */
typedef struct {
    unsigned long offset;
    int encoding;
    unsigned long byte_size;
    vd_type_desc_t *nested;
    unsigned bit_size;
    unsigned bit_offset;
} vd_path_t;

static int resolve_member_path_by_type(vd_type_desc_t *type, const char *path,
                                       vd_path_t *out)
{
    out->offset = 0;
    out->encoding = -1;
    out->byte_size = 0;
    out->nested = type;
    out->bit_size = 0;
    out->bit_offset = 0;
    vd_type_desc_t *cur = type;

    while (path && *path) {
        /* 分隔符：点或箭头（箭头基址已由调用方解引用，这里跳过即可） */
        if (*path == '.') { ++path; continue; }
        if (*path == '-' && path[1] == '>') { path += 2; continue; }

        if (*path == '[') {
            const char *close = strchr(path, ']');
            if (!close) return -1;
            char ibuf[32];
            size_t ilen = (size_t)(close - path - 1);
            if (ilen == 0 || ilen >= sizeof(ibuf)) return -1;
            memcpy(ibuf, path + 1, ilen);
            ibuf[ilen] = '\0';
            char *ep = NULL;
            unsigned long idx = strtoul(ibuf, &ep, 10);
            if (ep == ibuf || *ep != '\0') return -1;
            /* STL vector 的元素信息借用 _M_start 指针类型；个数运行时未知，不越界检查 */
            vd_type_desc_t *elem = cur;
            int dynamic = 0;
            if (cur && cur->is_stl_vector && cur->stl_elem_ptr) {
                elem = cur->stl_elem_ptr;
                dynamic = 1;
            }
            /* STL string 的 [i] 是 char 元素 */
            if (cur && cur->is_stl_string) {
                out->encoding = VD_ATE_signed_char;
                out->byte_size = 1;
                cur = NULL;
                path = close + 1;
                continue;
            }
            if (!elem || !elem->elem_size) return -1;
            if (!dynamic && elem->elem_count && idx >= elem->elem_count) return -1;
            out->offset += idx * elem->elem_size;
            out->encoding = elem->elem_encoding;
            out->byte_size = elem->elem_size;
            cur = elem->elem_type;
            path = close + 1;
        } else {
            const char *end = path;
            while (*end && *end != '.' && *end != '[' &&
                   !(*end == '-' && end[1] == '>')) ++end;
            size_t n = (size_t)(end - path);
            if (!cur || n == 0) return -1;
            vd_member_desc_t *found = NULL;
            for (int i = 0; i < cur->member_count; ++i) {
                vd_member_desc_t *m = &cur->members[i];
                if (m->name && strlen(m->name) == n && strncmp(m->name, path, n) == 0) {
                    found = m;
                    break;
                }
            }
            if (!found) return -1;
            if (found->bit_size) {
                /* 位域：bit_offset 相对包含该位域的结构体起始。
                 * 若嵌套，父成员的字节偏移需折算进位偏移。 */
                out->bit_offset = found->bit_offset + (unsigned long)out->offset * 8;
                out->bit_size = found->bit_size;
                out->encoding = found->encoding;
                out->byte_size = found->byte_size;
                cur = NULL;
            } else {
                out->offset += found->offset;
                out->encoding = found->encoding;
                out->byte_size = found->byte_size;
                cur = found->nested;
            }
            path = end;
        }
    }
    out->nested = cur;
    return 0;
}

/* 沿成员路径解析出结果（从变量的类型出发） */
static int resolve_member_path(const vd_var_desc_t *v, const char *path, vd_path_t *out)
{
    out->offset = 0;
    out->encoding = v->encoding;
    out->byte_size = v->byte_size;
    out->nested = v->type;
    out->bit_size = 0;
    out->bit_offset = 0;
    if (!path || !*path) return 0;
    return resolve_member_path_by_type(v->type, path, out);
}

/* 从被调试进程读取 std::basic_string<char> 的内容并格式化为带引号字符串。
 * _M_p 始终指向字符数据首地址（SSO 时指向对象内 local_buf，堆分配时指向堆），
 * _M_string_length 给出长度；因此无需执行任何被调试进程代码。 */
static char *format_stl_string(const vd_debugger_t *dbg, unsigned long long base,
                               const vd_type_desc_t *td)
{
    unsigned long long p = read_int(dbg, base + td->stl_str_p_off, sizeof(void *), 0);
    unsigned long long len = read_int(dbg, base + td->stl_str_len_off, sizeof(void *), 0);
    if (!p || len > 4096) return vd_xstrdup(len ? "\"<无法读取>\"" : "\"\"");

    size_t n = (size_t)len;
    char raw[512];
    size_t cap = sizeof(raw) - 1;
    int truncated = (n > cap);
    if (truncated) n = cap;
    memset(raw, 0, sizeof(raw));
    if (n && vd_read_mem(dbg, p, raw, n) != VD_OK)
        return vd_xstrdup("\"<无法读取>\"");

    char out[540];
    size_t used = 0;
    out[used++] = '"';
    memcpy(out + used, raw, n);
    used += n;
    if (truncated && used + 3 < sizeof(out)) {
        out[used++] = '.'; out[used++] = '.'; out[used++] = '.';
    }
    out[used++] = '"';
    out[used] = '\0';
    return vd_xstrdup(out);
}

/* 格式化 pair<Key,Value> 节点中的 first/second，写入 buf。 */
static void format_map_pair(const vd_debugger_t *dbg, unsigned long long pair_addr,
                            const vd_type_desc_t *td, char *buf, size_t cap,
                            size_t *used)
{
    const vd_member_desc_t *first = NULL, *second = NULL;
    if (td) {
        for (int i = 0; i < td->member_count; ++i) {
            if (!first && td->members[i].name && strcmp(td->members[i].name, "first") == 0)
                first = &td->members[i];
            if (!second && td->members[i].name && strcmp(td->members[i].name, "second") == 0)
                second = &td->members[i];
        }
    }
    /* 回退布局：pair 的 first 在 0，second 在 8（int 键的典型布局） */
    unsigned long first_off = first ? first->offset : 0;
    unsigned long second_off = second ? second->offset : 8;

    size_t room = cap - *used;
    char *k = NULL, *v = NULL;
    if (first && first->nested) {
        k = format_aggregate(dbg, pair_addr + first_off, first->nested, 2);
    } else if (first) {
        int sgn = (first->encoding == VD_ATE_signed || first->encoding == VD_ATE_signed_char);
        unsigned long long raw = first->bit_size
            ? read_bitfield(dbg, pair_addr, first->bit_offset, first->bit_size, sgn)
            : read_int(dbg, pair_addr + first_off, first->byte_size, sgn);
        k = format_value(first->encoding, first->byte_size, raw);
    } else {
        unsigned long long raw = read_int(dbg, pair_addr, 4, 1);
        k = format_value(VD_ATE_signed, 4, raw);
    }

    if (second && second->nested) {
        v = format_aggregate(dbg, pair_addr + second_off, second->nested, 2);
    } else if (second) {
        int sgn = (second->encoding == VD_ATE_signed || second->encoding == VD_ATE_signed_char ||
                   second->encoding == VD_ATE_float);
        unsigned long long raw = second->bit_size
            ? read_bitfield(dbg, pair_addr, second->bit_offset, second->bit_size, sgn)
            : read_int(dbg, pair_addr + second_off, second->byte_size, sgn);
        v = format_value(second->encoding, second->byte_size, raw);
    } else {
        v = vd_xstrdup("?");
    }
    snprintf(buf + *used, room, "%s => %s", k ? k : "?", v ? v : "?");
    free(k);
    free(v);
    *used += strlen(buf + *used);
}

/* 中序遍历红黑树节点，把每个 pair 追加到 buf。maxnode 防止恶意/损坏指针导致死循环。 */
static void map_walk(const vd_debugger_t *dbg, unsigned long long node,
                     const vd_type_desc_t *td, char *buf, size_t cap,
                     size_t *used, int *count, int depth)
{
    if (!node || depth > 64 || *count >= 32 || *used + 96 >= cap) return;
    unsigned long long left = read_int(dbg, node + td->stl_map_left_off, sizeof(void *), 0);
    unsigned long long right = read_int(dbg, node + td->stl_map_right_off, sizeof(void *), 0);
    map_walk(dbg, left, td, buf, cap, used, count, depth + 1);
    if (*used + 96 >= cap || *count >= 32) return;
    if (*count > 0 && *used + 2 < cap) {
        buf[(*used)++] = ','; buf[(*used)++] = ' ';
    }
    format_map_pair(dbg, node + td->stl_map_pair_off, td->stl_map_pair_type,
                    buf, cap, used);
    ++*count;
    map_walk(dbg, right, td, buf, cap, used, count, depth + 1);
}

/* 聚合摘要：{x = 3, y = 7}；嵌套最多展开两层 */
static char *format_aggregate(const vd_debugger_t *dbg, unsigned long long base,
                              const vd_type_desc_t *td, int depth)
{
    if (!td || depth > 2) return vd_xstrdup("{...}");

    char buf[512];
    size_t used = 0;

    /* std::basic_string<char>：显示为带引号的字符串 */
    if (td->is_stl_string)
        return format_stl_string(dbg, base, td);

    /* std::map<K,V>：中序遍历红黑树，显示为 {k1 => v1, k2 => v2} */
    if (td->is_stl_map) {
        unsigned long long root = read_int(dbg, base + td->stl_map_root_off, sizeof(void *), 0);
        buf[used++] = '{';
        int count = 0;
        map_walk(dbg, root, td, buf, sizeof(buf), &used, &count, 0);
        if (used + 1 < sizeof(buf)) buf[used++] = '}';
        buf[used] = '\0';
        return vd_xstrdup(buf);
    }

    /* std::vector：元素个数运行时由 _M_finish - _M_start 算出，
     * 元素大小/编码/类型借用 stl_elem_ptr（T* 的描述）。 */
    if (td->is_stl_vector && td->stl_elem_ptr) {
        unsigned long long begin = read_int(dbg, base + td->stl_begin_off, sizeof(void *), 0);
        unsigned long long end = read_int(dbg, base + td->stl_end_off, sizeof(void *), 0);
        unsigned long esz = td->stl_elem_ptr->elem_size;
        unsigned long n = (esz && end >= begin) ? (unsigned long)((end - begin) / esz) : 0;
        if (n > 16) n = 16;
        buf[used++] = '[';
        vd_type_desc_t *et = td->stl_elem_ptr->elem_type;
        for (unsigned long i = 0; i < n && used + 64 < sizeof(buf); ++i) {
            if (used > 1) { buf[used++] = ','; buf[used++] = ' '; }
            size_t room = sizeof(buf) - used;
            unsigned long long a = begin + i * esz;
            if (et) {
                char *sub = format_aggregate(dbg, a, et, depth + 1);
                snprintf(buf + used, room, "%s", sub);
                free(sub);
            } else {
                int sgn = (td->stl_elem_ptr->elem_encoding == VD_ATE_signed ||
                           td->stl_elem_ptr->elem_encoding == VD_ATE_signed_char ||
                           td->stl_elem_ptr->elem_encoding == VD_ATE_float);
                unsigned long long raw = read_int(dbg, a, esz, sgn);
                char *val = format_value(td->stl_elem_ptr->elem_encoding, esz, raw);
                snprintf(buf + used, room, "%s", val);
                free(val);
            }
            used += strlen(buf + used);
        }
        if (used + 1 < sizeof(buf)) buf[used++] = ']';
        buf[used] = '\0';
        return vd_xstrdup(buf);
    }

    if (td->is_array) {
        buf[used++] = '[';
        unsigned long n = td->elem_count;
        if (n > 16) n = 16;   /* 摘要最多显示 16 个元素 */
        for (unsigned long i = 0; i < n && used + 64 < sizeof(buf); ++i) {
            if (used > 1) { buf[used++] = ','; buf[used++] = ' '; }
            size_t room = sizeof(buf) - used;
            unsigned long long a = base + i * td->elem_size;
            if (td->elem_type) {
                char *sub = format_aggregate(dbg, a, td->elem_type, depth + 1);
                snprintf(buf + used, room, "%s", sub);
                free(sub);
            } else {
                int sgn = (td->elem_encoding == VD_ATE_signed ||
                           td->elem_encoding == VD_ATE_signed_char ||
                           td->elem_encoding == VD_ATE_float);
                unsigned long long raw = read_int(dbg, a, td->elem_size, sgn);
                char *val = format_value(td->elem_encoding, td->elem_size, raw);
                snprintf(buf + used, room, "%s", val);
                free(val);
            }
            used += strlen(buf + used);
        }
        if (td->elem_count > 16 && used + 24 < sizeof(buf)) {
            snprintf(buf + used, sizeof(buf) - used, ", ... (%lu)", td->elem_count);
            used += strlen(buf + used);
        }
        if (used + 1 < sizeof(buf)) buf[used++] = ']';
        buf[used] = '\0';
        return vd_xstrdup(buf);
    }

    buf[used++] = '{';
    for (int i = 0; i < td->member_count && used + 64 < sizeof(buf); ++i) {
        const vd_member_desc_t *m = &td->members[i];
        if (!m->name) continue;         /* 继承基类匿名成员跳过 */
        if (used > 1) { buf[used++] = ','; buf[used++] = ' '; }
        size_t room = sizeof(buf) - used;
        if (m->nested) {
            char *sub = format_aggregate(dbg, base + m->offset, m->nested, depth + 1);
            snprintf(buf + used, room, "%s = %s", m->name, sub);
            free(sub);
        } else {
            int sgn = (m->encoding == VD_ATE_signed || m->encoding == VD_ATE_signed_char ||
                       m->encoding == VD_ATE_float);
            unsigned long long raw;
            if (m->bit_size)
                raw = read_bitfield(dbg, base, m->bit_offset, m->bit_size, sgn);
            else
                raw = read_int(dbg, base + m->offset, m->byte_size, sgn);
            char *val = format_value(m->encoding, m->byte_size, raw);
            snprintf(buf + used, room, "%s = %s", m->name, val);
            free(val);
        }
        used += strlen(buf + used);
    }
    if (used + 1 < sizeof(buf)) buf[used++] = '}';
    buf[used] = '\0';
    return vd_xstrdup(buf);
}

/* 求值变量或成员路径并格式化；失败返回 NULL */
static char *eval_var_string(vd_debugger_t *dbg, const vd_regs_t *regs,
                             vd_func_desc_t *f, unsigned long rel_pc,
                             const char *expr)
{
    char base[256];
    int arrow = 0;
    const char *path = split_path(expr, base, sizeof(base), &arrow);
    vd_var_desc_t *v = find_var(f, base, rel_pc);
    if (!v) return NULL;

    eval_result_t res;
    if (eval_expr(dbg, regs, v, rel_pc, &res) != 0 || !res.has_result)
        return NULL;

    vd_path_t pr;
    unsigned long long obj_addr;

    if (arrow) {
        /* 指针成员：res 在寄存器时其值即对象地址；在内存时先解引用一次。
         * 指向的聚合类型来自 DWARF 指针类型的 DW_AT_type。 */
        if (!path || !*path || !v->type) return NULL;
        obj_addr = res.is_value ? res.value
                                : read_int(dbg, res.value, sizeof(void *), 0);
        /* 指针类型的 elem_type 才是 -> 之后的聚合类型 */
        vd_type_desc_t *base_type = v->type;
        if (base_type->is_pointer && base_type->elem_type)
            base_type = base_type->elem_type;
        if (resolve_member_path_by_type(base_type, path, &pr) != 0)
            return NULL;
    } else {
        if (res.is_value)
            return format_value(v->encoding, v->byte_size, res.value);
        /* 纯指针变量：显示指针值，而不是变量自身的存储地址 */
        if (!path && v->encoding == VD_ATE_address)
            return format_value(v->encoding, v->byte_size,
                                read_int(dbg, res.value, v->byte_size, 0));
        obj_addr = res.value;
        /* 指针变量的 [index]：先取指针值作为基址，再按指向类型步长偏移 */
        if (path && path[0] == '[' && v->type && v->type->is_pointer)
            obj_addr = read_int(dbg, obj_addr, v->byte_size, 0);
        /* STL vector 的 [index]：先读 _M_start 指针作为元素基址 */
        if (path && path[0] == '[' && v->type && v->type->is_stl_vector)
            obj_addr = read_int(dbg, obj_addr + v->type->stl_begin_off, sizeof(void *), 0);
        /* STL string 的 [index]：先读 _M_p 指针作为字符基址 */
        if (path && path[0] == '[' && v->type && v->type->is_stl_string)
            obj_addr = read_int(dbg, obj_addr + v->type->stl_str_p_off, sizeof(void *), 0);
        if (resolve_member_path(v, path, &pr) != 0)
            return NULL;
    }

    unsigned long long addr = obj_addr + pr.offset;
    if (pr.encoding < 0 && pr.nested)
        return format_aggregate(dbg, addr, pr.nested, 0);

    int sgn = (pr.encoding == VD_ATE_signed || pr.encoding == VD_ATE_signed_char ||
               pr.encoding == VD_ATE_float);
    unsigned long long raw;
    if (pr.bit_size)
        raw = read_bitfield(dbg, addr, pr.bit_offset, pr.bit_size, sgn);
    else
        raw = read_int(dbg, addr, pr.byte_size, sgn);
    return format_value(pr.encoding, pr.byte_size, raw);
}

/* 在当前帧按名称求值局部变量/参数（支持 obj.field 路径） */
/*
 * 全局 / 静态变量的符号表回退。
 *
 * DWARF 的变量查找只在"当前函数"的 DIE 树里走，全局变量挂在编译单元下，
 * 因此 p counter 会落空。符号表里有它的地址与大小，足够读出标量值。
 * 类型信息缺失，按无符号解释；需要类型/成员访问时应当补 DWARF 的 CU 级查找。
 *
 * 只接受简单标识符：a.b / p->x 依赖类型布局，符号表给不了答案。
 */
static int simple_ident(const char *name)
{
    if (!name || !*name) return 0;
    for (const char *p = name; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '_' || c == ':')) return 0;
    }
    return 1;
}

/* 找出承载全局变量的伪函数条目（DWARF 加载时生成，名字固定）。 */
static vd_func_desc_t *find_globals_func(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->funcs) return NULL;
    for (int i = 0; i < dbg->func_count; ++i)
        if (dbg->funcs[i].name && strcmp(dbg->funcs[i].name, "<globals>") == 0)
            return &dbg->funcs[i];
    return NULL;
}

static vd_status_t eval_global_symbol(vd_debugger_t *dbg, const char *name, char **out)
{
    if (!simple_ident(name)) return VD_ERR_NOTFOUND;

    unsigned long addr = 0, size = 0;
    int is_obj = 0;
    if (vd_sym_query(dbg, name, &addr, &size, &is_obj) != 0) return VD_ERR_NOTFOUND;
    if (!is_obj) return VD_ERR_NOTFOUND;   /* 函数由上层按"地址 <名字>"显示 */

    size_t n = size;
    if (n == 0 || n > 8) n = 8;
    unsigned char raw[8] = {0};
    if (vd_read_mem(dbg, (unsigned long long)addr + dbg->load_base, raw, n) != VD_OK)
        return VD_ERR_NOTFOUND;

    unsigned long long u = 0;
    for (size_t i = 0; i < n; ++i) u |= (unsigned long long)raw[i] << (8 * i);

    char buf[128];
    snprintf(buf, sizeof(buf), "%llu (0x%llx)", u, u);
    *out = vd_xstrdup(buf);
    return *out ? VD_OK : VD_ERR_NOMEM;
}

static vd_status_t set_global_symbol(vd_debugger_t *dbg, const char *name, const char *value)
{
    if (!simple_ident(name)) return VD_ERR_NOTFOUND;

    unsigned long addr = 0, size = 0;
    int is_obj = 0;
    if (vd_sym_query(dbg, name, &addr, &size, &is_obj) != 0 || !is_obj)
        return VD_ERR_NOTFOUND;

    char *end = NULL;
    unsigned long long v = strtoull(value, &end, 0);
    if (end == value) return VD_ERR_PARSE;

    size_t n = size ? size : 8;
    if (n > 8) return VD_ERR_NOTSUP;
    unsigned char raw[8];
    for (size_t i = 0; i < n; ++i) raw[i] = (unsigned char)((v >> (8 * i)) & 0xff);

    return vd_write_mem(dbg, (unsigned long long)addr + dbg->load_base, raw, n) == VD_OK
               ? VD_OK : VD_ERR_SYSCALL;
}

/* 按作用域顺序在 DWARF 里找变量并求值，返回非 NULL 即命中。
 *
 * 顺序是有讲究的：
 *   1. 当前栈帧的局部/参数 —— 同名时局部必须优先（C 的作用域规则）；
 *   2. DWARF 里的全局变量（挂在伪函数 <globals> 下）—— PE 上这是唯一能
 *      看到全局变量的地方，因为 MinGW 把全局变量当静态符号，根本不写进
 *      COFF 符号表。
 *
 * 这里不查符号表：符号表只知道"某个地址叫什么"，不知道类型，展开
 * 成员/数组还得靠 DWARF。符号表回退由调用方按需追加。 */
static char *eval_scoped_var(vd_debugger_t *dbg, const vd_regs_t *regs,
                             vd_func_desc_t *f, unsigned long rel_pc,
                             const char *name)
{
    if (f) {
        char *s = eval_var_string(dbg, regs, f, rel_pc, name);
        if (s) return s;
    }
    vd_func_desc_t *g = find_globals_func(dbg);
    if (g) {
        char *s = eval_var_string(dbg, regs, g, rel_pc, name);
        if (s) return s;
    }
    return NULL;
}

vd_status_t vd_eval_variable(vd_debugger_t *dbg, const char *name, char **out)
{
    if (!dbg || !name || !out) return VD_ERR_INVAL;
    *out = NULL;

    /* 不能因为 funcs == NULL 就提前返回：attach 到没带 -g 的程序时，
       全局变量仍然应该能看。 */
    if (dbg->pid > 0 && dbg->funcs) {
        vd_regs_t regs;
        unsigned long rel_pc = 0;
        vd_func_desc_t *f = NULL;
        int ok = (frame_context(dbg, &regs, &rel_pc, &f) == 0);
        *out = eval_scoped_var(dbg, &regs, ok ? f : NULL, rel_pc, name);
        if (*out) return VD_OK;
    }

    /* 第 3 段：符号表 —— 没有 -g 的程序只剩这条路。 */
    return eval_global_symbol(dbg, name, out);
}

/* ------------------------------------------------------------------ */
/* 条件表达式求值（用于条件断点）                                     */
/*                                                                    */
/* 一个小型递归下降解析器，支持：                                     */
/*   算术  + - * / %                                                   */
/*   比较  == != < > <= >=                                             */
/*   逻辑  && || !                                                     */
/*   括号  (...)                                                       */
/*   操作数：整/浮点字面量、当前帧变量（含 . / -> / [i] 路径）         */
/* 所有数值用 double 承载（整数在 2^53 内精确），结果非 0 视为真。     */
/* ------------------------------------------------------------------ */
typedef struct {
    vd_debugger_t *dbg;
    vd_regs_t *regs;
    vd_func_desc_t *func;
    unsigned long rel_pc;
    const char *p;
    int error;
} cond_ctx_t;

static double cond_or(cond_ctx_t *c);

static void cond_space(cond_ctx_t *c)
{
    while (*c->p && isspace((unsigned char)*c->p)) ++c->p;
}

/* primary: 括号 / 数字字面量 / 变量（含成员路径、索引） */
static double cond_primary(cond_ctx_t *c)
{
    cond_space(c);

    if (*c->p == '(') {
        ++c->p;
        double v = cond_or(c);
        cond_space(c);
        if (*c->p != ')') { c->error = 1; return 0.0; }
        ++c->p;
        return v;
    }

    if (isdigit((unsigned char)*c->p) ||
        (*c->p == '.' && isdigit((unsigned char)c->p[1]))) {
        char *end = NULL;
        double d = strtod(c->p, &end);
        if (end == c->p) { c->error = 1; return 0.0; }
        c->p = end;
        return d;
    }

    /* 变量名：一直读到运算符边界；"->" 属于成员路径，不能当成减号。
       `$` 前缀（gdb 习惯的寄存器写法）允许出现，但只对寄存器生效——
       这样 `p $rbp-8`、`p/x $rax` 与 `x $rbp-16` 的写法能对上。 */
    int dollar = 0;
    if (*c->p == '$') { dollar = 1; ++c->p; }

    const char *start = c->p;
    while (*c->p) {
        char ch = *c->p;
        if (ch == '-' && c->p[1] == '>') { c->p += 2; continue; }
        if (isspace((unsigned char)ch) || strchr("+-*/%<>=&|!(),", ch)) break;
        ++c->p;
    }
    if (c->p == start) { c->error = 1; return 0.0; }

    size_t len = (size_t)(c->p - start);
    char *name = vd_xmalloc(len + 1);
    memcpy(name, start, len);
    name[len] = '\0';

    /* 寄存器名优先，其次才是 DWARF 变量/成员路径 */
    unsigned long long rv = 0;
    if (reg_by_name(c->regs, name, &rv) == 0) {
        free(name);
        return (double)rv;
    }
    /* 带 $ 却不是寄存器：说明用户想写寄存器却写错了名字，
       直接报错比退到变量查找更有帮助（变量名不会以 $ 开头）。 */
    if (dollar) { free(name); c->error = 1; return 0.0; }
    if (!c->func) { c->error = 1; free(name); return 0.0; }

    /* 作用域顺序与 print 一致：局部 → DWARF 全局。少了这一段，
       表达式里的全局变量（比如条件断点 `counter == 5`）会直接求值失败，
       而单独 `p counter` 却是好好的。 */
    char *text = eval_scoped_var(c->dbg, c->regs, c->func, c->rel_pc, name);
    free(name);
    if (!text) { c->error = 1; return 0.0; }
    char *end = NULL;
    double d = strtod(text, &end);
    free(text);
    if (end == text) { c->error = 1; return 0.0; }
    return d;
}

/* unary: ! / - / + */
static double cond_unary(cond_ctx_t *c)
{
    cond_space(c);
    if (*c->p == '!' && strncmp(c->p, "!=", 2) != 0) {
        ++c->p;
        return cond_unary(c) == 0.0 ? 1.0 : 0.0;
    }
    if (*c->p == '-') { ++c->p; return -cond_unary(c); }
    if (*c->p == '+') { ++c->p; return cond_unary(c); }
    return cond_primary(c);
}

static double cond_mul(cond_ctx_t *c)
{
    double a = cond_unary(c);
    for (;;) {
        cond_space(c);
        char op = *c->p;
        if (op != '*' && op != '/' && op != '%') break;
        ++c->p;
        double b = cond_unary(c);
        if (op == '*') {
            a *= b;
        } else if (b == 0.0) {
            c->error = 1;
            return 0.0;
        } else if (op == '/') {
            a /= b;
        } else {
            a = (double)((long long)a % (long long)b);
        }
    }
    return a;
}

static double cond_add(cond_ctx_t *c)
{
    double a = cond_mul(c);
    for (;;) {
        cond_space(c);
        char op = *c->p;
        if (op != '+' && op != '-') break;
        ++c->p;
        double b = cond_mul(c);
        if (op == '+') a += b; else a -= b;
    }
    return a;
}

static double cond_cmp(cond_ctx_t *c)
{
    double a = cond_add(c);
    cond_space(c);
    int op = 0;
    if (strncmp(c->p, "==", 2) == 0) { op = 1; c->p += 2; }
    else if (strncmp(c->p, "!=", 2) == 0) { op = 2; c->p += 2; }
    else if (strncmp(c->p, "<=", 2) == 0) { op = 3; c->p += 2; }
    else if (strncmp(c->p, ">=", 2) == 0) { op = 4; c->p += 2; }
    else if (*c->p == '<') { op = 5; ++c->p; }
    else if (*c->p == '>') { op = 6; ++c->p; }
    if (!op) return a;

    double b = cond_add(c);
    switch (op) {
    case 1: return a == b ? 1.0 : 0.0;
    case 2: return a != b ? 1.0 : 0.0;
    case 3: return a <= b ? 1.0 : 0.0;
    case 4: return a >= b ? 1.0 : 0.0;
    case 5: return a <  b ? 1.0 : 0.0;
    default: return a >  b ? 1.0 : 0.0;
    }
}

static double cond_and(cond_ctx_t *c)
{
    double a = cond_cmp(c);
    for (;;) {
        cond_space(c);
        if (strncmp(c->p, "&&", 2) != 0) break;
        c->p += 2;
        double b = cond_cmp(c);
        a = (a != 0.0 && b != 0.0) ? 1.0 : 0.0;
    }
    return a;
}

static double cond_or(cond_ctx_t *c)
{
    double a = cond_and(c);
    for (;;) {
        cond_space(c);
        if (strncmp(c->p, "||", 2) != 0) break;
        c->p += 2;
        double b = cond_and(c);
        a = (a != 0.0 || b != 0.0) ? 1.0 : 0.0;
    }
    return a;
}

/* 在当前帧上下文求值 C 风格表达式，返回 double 数值 */
int vd_eval_number(vd_debugger_t *dbg, const char *expr, double *out)
{
    if (!dbg || !expr || !out) return -1;
    *out = 0.0;
    if (dbg->pid <= 0) return -1;

    vd_regs_t regs;
    memset(&regs, 0, sizeof(regs));
    unsigned long rel_pc = 0;
    vd_func_desc_t *f = NULL;
    /* 定位失败时仍允许纯字面量/寄存器表达式，只是无法解析局部变量 */
    (void)frame_context(dbg, &regs, &rel_pc, &f);

    cond_ctx_t c;
    memset(&c, 0, sizeof(c));
    c.dbg = dbg;
    c.regs = &regs;
    c.func = f;
    c.rel_pc = rel_pc;
    c.p = expr;

    double v = cond_or(&c);
    cond_space(&c);
    if (c.error || *c.p != '\0') return -1;
    *out = v;
    return 0;
}

/* 条件断点适配：把数值表达式的非零结果视为真 */
int vd_eval_condition(vd_debugger_t *dbg, const char *expr, int *result)
{
    if (!result) return -1;
    *result = 0;
    double v = 0.0;
    if (vd_eval_number(dbg, expr, &v) != 0) return -1;
    if (getenv("VD_COND_DEBUG")) {
        /* 条件不成立就悄悄跳过，出问题时完全无从下手；这个开关把
           求值结果打出来，至少能判断是"值不对"还是"表达式没解析"。 */
        fprintf(stderr, "[cond] %s => %g\n", expr, v);
    }
    *result = (v != 0.0) ? 1 : 0;
    return 0;
}

/* 求表达式的运行时地址与字节大小（供监视点使用）。
 * 支持与 print 相同的路径语法：n、p.x、ptr->f、arr[i]、v[i] 等。
 * 位于寄存器中的变量没有稳定内存地址，返回 -1。 */
int vd_eval_expr_addr(vd_debugger_t *dbg, const char *expr,
                      unsigned long long *out_addr, unsigned long *out_size)
{
    if (!dbg || !expr || !out_addr || !out_size) return -1;
    *out_addr = 0;
    *out_size = 0;

    vd_regs_t regs;
    unsigned long rel_pc = 0;
    vd_func_desc_t *f = NULL;
    if (frame_context(dbg, &regs, &rel_pc, &f) != 0) return -1;

    char base[256];
    int arrow = 0;
    const char *path = split_path(expr, base, sizeof(base), &arrow);
    vd_var_desc_t *v = find_var(f, base, rel_pc);
    if (!v) return -1;

    eval_result_t res;
    if (eval_expr(dbg, &regs, v, rel_pc, &res) != 0 || !res.has_result) return -1;
    if (res.is_value) return -1;   /* 寄存器中的变量不可监视 */

    vd_path_t pr;
    unsigned long long obj_addr = res.value;

    if (arrow) {
        if (!path || !*path || !v->type) return -1;
        obj_addr = read_int(dbg, res.value, sizeof(void *), 0);
        vd_type_desc_t *base_type = v->type;
        if (base_type->is_pointer && base_type->elem_type)
            base_type = base_type->elem_type;
        if (resolve_member_path_by_type(base_type, path, &pr) != 0) return -1;
    } else {
        obj_addr = res.value;
        if (path && path[0] == '[' && v->type && v->type->is_pointer)
            obj_addr = read_int(dbg, obj_addr, v->byte_size, 0);
        if (path && path[0] == '[' && v->type && v->type->is_stl_vector)
            obj_addr = read_int(dbg, obj_addr + v->type->stl_begin_off, sizeof(void *), 0);
        if (path && path[0] == '[' && v->type && v->type->is_stl_string)
            obj_addr = read_int(dbg, obj_addr + v->type->stl_str_p_off, sizeof(void *), 0);
        if (resolve_member_path(v, path, &pr) != 0) return -1;
    }

    *out_addr = obj_addr + pr.offset;
    *out_size = pr.byte_size ? pr.byte_size : 1;
    return 0;
}

/* 列出当前帧全部局部变量（按名字去重，只取当前作用域内可见的） */
vd_status_t vd_info_locals(const vd_debugger_t *dbg, char ***out_names,
                           char ***out_values, int *out_count)
{
    if (!dbg || !out_names || !out_values || !out_count) return VD_ERR_INVAL;
    *out_names = NULL;
    *out_values = NULL;
    *out_count = 0;
    if (dbg->pid <= 0 || !dbg->funcs) return VD_ERR_NOTFOUND;

    vd_regs_t regs;
    unsigned long rel_pc = 0;
    vd_func_desc_t *f = NULL;
    if (frame_context(dbg, &regs, &rel_pc, &f) != 0) return VD_ERR_NOTFOUND;

    /* 第一遍：收集可见且唯一的名字 */
    const char **names = vd_xmalloc(sizeof(char *) * (f->var_count + 1));
    int n = 0;
    for (int i = 0; i < f->var_count; ++i) {
        const vd_var_desc_t *v = &f->vars[i];
        if (v->scope_low && (rel_pc < v->scope_low || rel_pc >= v->scope_high))
            continue;
        int dup = 0;
        for (int j = 0; j < n; ++j)
            if (strcmp(names[j], v->name) == 0) { dup = 1; break; }
        if (!dup) names[n++] = v->name;
    }
    if (n == 0) { free(names); return VD_ERR_NOTFOUND; }

    char **out_n = vd_xmalloc(sizeof(char *) * n);
    char **out_v = vd_xmalloc(sizeof(char *) * n);
    int count = 0;
    for (int i = 0; i < n; ++i) {
        char *val = eval_var_string((vd_debugger_t *)dbg, &regs, f, rel_pc, names[i]);
        if (!val) continue;
        out_n[count] = vd_xstrdup(names[i]);
        out_v[count] = val;
        ++count;
    }
    free(names);

    if (count == 0) { free(out_n); free(out_v); return VD_ERR_NOTFOUND; }
    *out_names = out_n;
    *out_values = out_v;
    *out_count = count;
    return VD_OK;
}

void vd_locals_free(char **names, char **values, int count)
{
    if (!names && !values) return;
    for (int i = 0; i < count; ++i) {
        free(names ? names[i] : NULL);
        free(values ? values[i] : NULL);
    }
    free(names);
    free(values);
}

/* 解析用户输入的值为机器字节（小端），支持整数/浮点/十六进制/负数 */
static int parse_value(int encoding, const char *text,
                       unsigned char *buf, size_t sz)
{
    char *end = NULL;
    unsigned long long raw = 0;

    if (encoding == VD_ATE_float && (sz == 4 || sz == 8)) {
        double d = strtod(text, &end);
        if (end == text || *end != '\0') return -1;
        if (sz == 4) {
            float f = (float)d;
            memcpy(buf, &f, 4);
        } else {
            memcpy(buf, &d, 8);
        }
        return 0;
    }

    const char *p = text;
    int neg = 0;
    if (*p == '-' || *p == '+') { neg = (*p == '-'); ++p; }
    int base = 10;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { base = 16; p += 2; }
    errno = 0;
    raw = strtoull(p, &end, base);
    if (end == p || *end != '\0' || errno == ERANGE) return -1;
    if (neg) raw = 0ULL - raw;

    for (size_t i = 0; i < sz; ++i)
        buf[i] = (unsigned char)(raw >> (8 * i));
    return 0;
}

/* 在当前帧设置局部变量的值（支持 obj.field / ptr->field） */
vd_status_t vd_set_variable(vd_debugger_t *dbg, const char *name, const char *value)
{
    if (!dbg || !name || !value) return VD_ERR_INVAL;
    if (dbg->pid <= 0) return VD_ERR_STATE;

    vd_regs_t regs;
    unsigned long rel_pc = 0;
    vd_func_desc_t *f = NULL;
    /* 没有调试信息（release 构建 / attach 到剥离符号的进程）时，
       只剩符号表这一条路：全局变量按它的地址与大小写回。 */
    if (!dbg->funcs || frame_context(dbg, &regs, &rel_pc, &f) != 0)
        return set_global_symbol(dbg, name, value);

    char base[256];
    int arrow = 0;
    const char *path = split_path(name, base, sizeof(base), &arrow);
    vd_var_desc_t *v = find_var(f, base, rel_pc);
    if (!v) {
        /* 不在当前函数作用域：可能是全局/静态变量，直接按符号地址写 */
        if (arrow) return VD_ERR_NOTFOUND;
        return set_global_symbol(dbg, name, value);
    }

    eval_result_t res;
    if (eval_expr(dbg, &regs, v, rel_pc, &res) != 0 || !res.has_result)
        return VD_ERR_NOTFOUND;

    vd_path_t pr;
    unsigned long long obj_addr = res.value;

    if (arrow) {
        /* 指针成员写入：先取指针指向的对象基址，再从指向类型解析路径 */
        if (!path || !v->type) return VD_ERR_NOTSUP;
        if (!res.is_value)
            obj_addr = read_int(dbg, res.value, sizeof(void *), 0);
        /* 指针类型的 elem_type 才是 -> 之后的聚合类型 */
        vd_type_desc_t *base_type = v->type;
        if (base_type->is_pointer && base_type->elem_type)
            base_type = base_type->elem_type;
        if (resolve_member_path_by_type(base_type, path, &pr) != 0)
            return VD_ERR_NOTFOUND;
    } else {
        if (res.is_value) return VD_ERR_NOTSUP;   /* 寄存器中的标量暂不支持写入 */
        obj_addr = res.value;
        /* 指针变量的 [index]：先取指针值作为基址 */
        if (path && path[0] == '[' && v->type && v->type->is_pointer)
            obj_addr = read_int(dbg, obj_addr, v->byte_size, 0);
        /* STL vector 的 [index]：先读 _M_start 指针作为元素基址 */
        if (path && path[0] == '[' && v->type && v->type->is_stl_vector)
            obj_addr = read_int(dbg, obj_addr + v->type->stl_begin_off, sizeof(void *), 0);
        /* STL string 的 [index]：先读 _M_p 指针作为字符基址 */
        if (path && path[0] == '[' && v->type && v->type->is_stl_string)
            obj_addr = read_int(dbg, obj_addr + v->type->stl_str_p_off, sizeof(void *), 0);
        if (resolve_member_path(v, path, &pr) != 0)
            return VD_ERR_NOTFOUND;
    }

    unsigned long long addr = obj_addr + pr.offset;
    if (pr.bit_size) {
        /* 位域写入：parse_value 先按字节算出机器值，再按位读-改-写 */
        unsigned char buf[16] = {0};
        if (parse_value(pr.encoding, value, buf, pr.byte_size ? pr.byte_size : 4) != 0)
            return VD_ERR_PARSE;
        unsigned long long raw = 0;
        size_t sz = pr.byte_size ? pr.byte_size : 4;
        for (size_t i = 0; i < sz && i < 8; ++i) raw |= (unsigned long long)buf[i] << (8 * i);
        return write_bitfield(dbg, addr, pr.bit_offset, pr.bit_size, raw) == 0
                   ? VD_OK : VD_ERR_SYSCALL;
    }
    if (pr.encoding < 0 || pr.byte_size == 0 || pr.byte_size > 16) return VD_ERR_NOTSUP;

    unsigned char buf[16] = {0};
    if (parse_value(pr.encoding, value, buf, pr.byte_size) != 0) return VD_ERR_PARSE;
    return vd_write_mem(dbg, addr, buf, pr.byte_size) == VD_OK
               ? VD_OK : VD_ERR_SYSCALL;
}
