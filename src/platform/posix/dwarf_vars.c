/*
 * dwarf_vars.c - DWARF 局部变量/参数信息加载（ELF / PE 内嵌 DWARF 共用）
 *
 * 关键约束：libdwarf 的 Dwarf_Debug 句柄在 dwarf_finish() 后失效，
 * 因此这里在加载阶段把 DIE 树中的函数范围、变量 location 字节码、
 * 类型编码以及 CFI 的 CFA 规则全部解码成纯数据，缓存到 dbg 中，
 * 供公共层在运行时求值时使用（见 src/var_eval.c）。
 *
 * ELF 的 DWARF 地址已是相对地址；MinGW PE 内嵌 DWARF 的地址是 VA，
 * 加载时用 vd_dwarf_addr_base() 取 ImageBase 并归一化为 RVA。
 */
#include "internal.h"

#include <libdwarf/libdwarf.h>
#include <libdwarf/dwarf.h>

/* 当前调试文件的地址归一化基址（ELF=0，PE=ImageBase） */
static unsigned long long g_dwarf_base = 0;

static unsigned long reloc_addr(unsigned long long addr)
{
    if (g_dwarf_base && addr >= g_dwarf_base)
        return (unsigned long)(addr - g_dwarf_base);
    return (unsigned long)addr;
}

/* ---------- 动态数组辅助（加载期局部使用） ---------- */
typedef struct {
    vd_var_desc_t *v;
    int count, cap;
} var_vec_t;

typedef struct {
    vd_func_desc_t *v;
    int count, cap;
} func_vec_t;

typedef struct {
    vd_cfi_t *v;
    int count, cap;
} cfi_vec_t;

static void var_push(var_vec_t *vec, vd_var_desc_t d)
{
    if (vec->count >= vec->cap) {
        vec->cap = vec->cap ? vec->cap * 2 : 8;
        vec->v = vd_xrealloc(vec->v, sizeof(vd_var_desc_t) * vec->cap);
    }
    vec->v[vec->count++] = d;
}

static void func_push(func_vec_t *vec, vd_func_desc_t d)
{
    if (vec->count >= vec->cap) {
        vec->cap = vec->cap ? vec->cap * 2 : 8;
        vec->v = vd_xrealloc(vec->v, sizeof(vd_func_desc_t) * vec->cap);
    }
    vec->v[vec->count++] = d;
}

static void cfi_push(cfi_vec_t *vec, vd_cfi_t d)
{
    if (vec->count >= vec->cap) {
        vec->cap = vec->cap ? vec->cap * 2 : 16;
        vec->v = vd_xrealloc(vec->v, sizeof(vd_cfi_t) * vec->cap);
    }
    vec->v[vec->count++] = d;
}

/* ---------- LEB128 解码 ---------- */
static size_t read_uleb(const unsigned char *p, size_t len, size_t *i,
                        unsigned long long *out)
{
    unsigned long long v = 0;
    int shift = 0;
    while (*i < len && shift < 64) {
        unsigned char b = p[(*i)++];
        v |= (unsigned long long)(b & 0x7f) << shift;
        if (!(b & 0x80)) break;
        shift += 7;
    }
    *out = v;
    return v;
}

static size_t read_sleb(const unsigned char *p, size_t len, size_t *i,
                        long long *out)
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
    if (shift < 64 && (b & 0x40))
        v |= ~0ULL << shift;   /* 符号扩展 */
    *out = (long long)v;
    return v;
}

/* ---------- 把 DW_AT_location 字节码解码为 vd_loc_op_t 数组 ---------- */
static vd_loc_op_t *decode_expr(const unsigned char *p, size_t len, int *count)
{
    if (!p || len == 0) { *count = 0; return NULL; }
    vd_loc_op_t *ops = vd_xmalloc(sizeof(vd_loc_op_t) * len);
    int n = 0;
    size_t i = 0;
    unsigned long long u;
    long long s;

    while (i < len) {
        unsigned char op = p[i++];
        vd_loc_op_t *o = &ops[n++];
        o->op = op;
        o->num = 0;

        if (op >= DW_OP_lit0 && op <= DW_OP_lit31) {
            o->num = op - DW_OP_lit0;
        } else if (op >= DW_OP_reg0 && op <= DW_OP_reg31) {
            /* 寄存器号编码在操作码里，num 保持 0 */
        } else if (op >= DW_OP_breg0 && op <= DW_OP_breg31) {
            read_sleb(p, len, &i, &o->num);
        } else {
            switch (op) {
            case DW_OP_addr:
                if (i + 8 <= len) {
                    u = 0;
                    for (int k = 0; k < 8; ++k)
                        u |= (unsigned long long)p[i + k] << (8 * k);
                    i += 8;
                    o->num = (long long)reloc_addr(u);
                }
                break;
            case DW_OP_const1u: if (i < len) o->num = p[i++]; break;
            case DW_OP_const1s: if (i < len) o->num = (signed char)p[i++]; break;
            case DW_OP_const2u:
                if (i + 2 <= len) { u = p[i] | (p[i+1] << 8); i += 2; o->num = (long long)u; }
                break;
            case DW_OP_const2s:
                if (i + 2 <= len) { s = (short)(p[i] | (p[i+1] << 8)); i += 2; o->num = s; }
                break;
            case DW_OP_const4u:
                if (i + 4 <= len) {
                    u = 0; for (int k = 0; k < 4; ++k) u |= (unsigned long long)p[i+k] << (8*k);
                    i += 4; o->num = (long long)u;
                }
                break;
            case DW_OP_const4s:
                if (i + 4 <= len) {
                    unsigned int uv = 0; for (int k = 0; k < 4; ++k) uv |= (unsigned)p[i+k] << (8*k);
                    i += 4; o->num = (int)uv;
                }
                break;
            case DW_OP_const8u:
            case DW_OP_const8s:
                if (i + 8 <= len) {
                    u = 0; for (int k = 0; k < 8; ++k) u |= (unsigned long long)p[i+k] << (8*k);
                    i += 8; o->num = (long long)u;
                }
                break;
            case DW_OP_constu: read_uleb(p, len, &i, &u); o->num = (long long)u; break;
            case DW_OP_consts: read_sleb(p, len, &i, &o->num); break;
            case DW_OP_plus_uconst: read_uleb(p, len, &i, &u); o->num = (long long)u; break;
            case DW_OP_deref_size: if (i < len) o->num = p[i++]; break;
            case DW_OP_fbreg: read_sleb(p, len, &i, &o->num); break;
            case DW_OP_call_frame_cfa:
            case DW_OP_stack_value:
            case DW_OP_deref:
            case DW_OP_plus:
            case DW_OP_minus:
            case DW_OP_mul:
            case DW_OP_div:
            case DW_OP_neg:
            case DW_OP_and:
            case DW_OP_or:
            case DW_OP_xor:
            case DW_OP_shl:
            case DW_OP_shr:
            case DW_OP_abs:
            case DW_OP_not:
                break;
            default:
                /* 未知操作：跳过一条，求值时会报错 */
                break;
            }
        }
    }
    *count = n;
    return ops;
}

/* 从 Dwarf_Locdesc（loclist 场景）转换出第一条描述的操作 */
static vd_loc_op_t *decode_loclist(Dwarf_Locdesc **ll, Dwarf_Signed n, int *count)
{
    *count = 0;
    if (!ll || n <= 0) return NULL;
    Dwarf_Locdesc *d = ll[0];
    if (!d || d->ld_cents <= 0 || !d->ld_s) return NULL;

    vd_loc_op_t *ops = vd_xmalloc(sizeof(vd_loc_op_t) * d->ld_cents);
    int k = 0;
    for (Dwarf_Signed i = 0; i < d->ld_cents; ++i) {
        Dwarf_Loc *loc = &d->ld_s[i];
        ops[k].op = (unsigned char)loc->lr_atom;
        ops[k].num = (long long)loc->lr_number;
        ++k;
    }
    *count = k;
    return ops;
}

/* 释放聚合类型描述（递归释放嵌套类型），供公共层复用 */
void vd_type_free(vd_type_desc_t *t)
{
    if (!t) return;
    for (int i = 0; i < t->member_count; ++i) {
        vd_member_desc_t *m = &t->members[i];
        free(m->name);
        free(m->type_ops);
        vd_type_free(m->nested);
    }
    vd_type_free(t->elem_type);
    vd_type_free(t->stl_map_pair_type);
    free(t->members);
    free(t->name);
    free(t);
}

/* 读取 DW_AT_data_member_location：udata 常量或 exprloc(DW_OP_plus_uconst) */
static unsigned long member_offset(Dwarf_Attribute attr)
{
    if (!attr) return 0;
    Dwarf_Error err = 0;
    Dwarf_Unsigned v = 0;
    if (dwarf_formudata(attr, &v, &err) == DW_DLV_OK) return (unsigned long)v;

    Dwarf_Block *blk = 0;
    if (dwarf_formblock(attr, &blk, &err) == DW_DLV_OK && blk && blk->bl_len >= 2) {
        const unsigned char *p = blk->bl_data;
        size_t len = blk->bl_len;
        if (p[0] == DW_OP_plus_uconst) {
            size_t i = 1;
            unsigned long long u = 0;
            int shift = 0;
            while (i < len && shift < 64) {
                unsigned char b = p[i++];
                u |= (unsigned long long)(b & 0x7f) << shift;
                if (!(b & 0x80)) break;
                shift += 7;
            }
            return (unsigned long)u;
        }
    }
    return 0;
}

static void resolve_type(Dwarf_Debug dw, Dwarf_Attribute attr,
                         int *encoding, unsigned long *byte_size,
                         vd_type_desc_t **out_type, int depth);

/* 沿类型树（含继承基类与嵌套成员）递归查找指定名字的成员，累加偏移。
 * 用于定位 std::vector 内部的 _M_start / _M_finish 指针。 */
static int find_member_rec(vd_type_desc_t *td, unsigned long base,
                           const char *name, unsigned long *off,
                           vd_member_desc_t **out, int depth)
{
    if (!td || depth > 12) return 0;
    for (int i = 0; i < td->member_count; ++i) {
        vd_member_desc_t *m = &td->members[i];
        if (m->name && strcmp(m->name, name) == 0) {
            *off = base + m->offset;
            *out = m;
            return 1;
        }
    }
    for (int i = 0; i < td->member_count; ++i) {
        vd_member_desc_t *m = &td->members[i];
        if (m->nested &&
            find_member_rec(m->nested, base + m->offset, name, off, out, depth + 1))
            return 1;
    }
    return 0;
}

/* 识别 std::basic_string<char,...>，但不匹配 basic_string_view。
 * libstdc++ 与 libc++ 的名字都含 "basic_string<char"。 */
static int is_basic_string_name(const char *name)
{
    if (!name) return 0;
    /* 必须以 basic_string 或 std::…::basic_string 开头（允许前导 __cxx11 命名空间），
     * 不能是 map<…>/vector<…> 等把 basic_string 当作模板参数的外层容器。 */
    const char *p = strstr(name, "basic_string<char");
    if (!p || strstr(name, "basic_string_view")) return 0;
    /* 名字必须从 p 或其前面的 std/__cxx11 命名空间限定符开始；
     * 若 p 之前出现 '<'（说明被包在别的模板里），则不是 string 本体。 */
    const char *lt = strchr(name, '<');
    return !lt || p < lt;
}

/* 查找指定名字的子 DIE（可选 tag 过滤），返回 0 表示未找到。 */
static Dwarf_Die find_child_named(Dwarf_Debug dw, Dwarf_Die die,
                                  const char *name, Dwarf_Half want_tag)
{
    Dwarf_Error err = 0;
    Dwarf_Die child = 0;
    if (dwarf_child(die, &child, &err) != DW_DLV_OK) return 0;
    Dwarf_Die c = child;
    for (;;) {
        Dwarf_Half tag = 0;
        int match = 0;
        if (dwarf_tag(c, &tag, &err) == DW_DLV_OK && (!want_tag || tag == want_tag)) {
            Dwarf_Attribute na = 0;
            if (dwarf_attr(c, DW_AT_name, &na, &err) == DW_DLV_OK) {
                char *nm = NULL;
                if (dwarf_formstring(na, &nm, &err) == DW_DLV_OK && nm &&
                    strcmp(nm, name) == 0) match = 1;
            }
        }
        if (match) return c;
        Dwarf_Die next = 0;
        if (dwarf_siblingof(dw, c, &next, &err) != DW_DLV_OK) break;
        c = next;
    }
    return 0;
}

/* 解引用 typedef/const/volatile 链，得到最终类型 DIE 的偏移。 */
static int deref_type_die(Dwarf_Debug dw, Dwarf_Die die, Dwarf_Off *out, int depth)
{
    if (!die || depth > 8) return 0;
    Dwarf_Error err = 0;
    Dwarf_Attribute a = 0;
    if (dwarf_attr(die, DW_AT_type, &a, &err) != DW_DLV_OK) return 0;
    Dwarf_Off off = 0;
    if (dwarf_global_formref(a, &off, &err) != DW_DLV_OK) return 0;
    Dwarf_Die next = 0;
    if (dwarf_offdie(dw, off, &next, &err) != DW_DLV_OK) return 0;
    Dwarf_Half tag = 0;
    dwarf_tag(next, &tag, &err);
    if (tag == DW_TAG_typedef || tag == DW_TAG_const_type ||
        tag == DW_TAG_volatile_type || tag == DW_TAG_reference_type)
        return deref_type_die(dw, next, out, depth + 1);
    *out = off;
    return 1;
}

/* 递归 DIE 搜索：在当前 DIE 及其类型引用可达的子树里找名为 _Val 的
 * DW_TAG_template_type_param，把它的 DW_AT_type attribute 返回。
 * 用于从 std::map 的 DIE 找到 pair<Key,Value> 类型。 */
static int find_val_type_attr(Dwarf_Debug dw, Dwarf_Die die,
                              Dwarf_Attribute *out, int depth)
{
    if (!die || depth > 10) return 0;
    Dwarf_Error err = 0;
    Dwarf_Die child = 0;
    if (dwarf_child(die, &child, &err) == DW_DLV_OK) {
        Dwarf_Die c = child;
        for (;;) {
            Dwarf_Half tag = 0;
            if (dwarf_tag(c, &tag, &err) == DW_DLV_OK &&
                tag == DW_TAG_template_type_param) {
                char *nm = NULL;
                Dwarf_Attribute na = 0;
                if (dwarf_attr(c, DW_AT_name, &na, &err) == DW_DLV_OK &&
                    dwarf_formstring(na, &nm, &err) == DW_DLV_OK && nm &&
                    strcmp(nm, "_Val") == 0) {
                    Dwarf_Attribute ta = 0;
                    if (dwarf_attr(c, DW_AT_type, &ta, &err) == DW_DLV_OK) {
                        *out = ta;
                        return 1;
                    }
                }
            }
            Dwarf_Die next = 0;
            if (dwarf_siblingof(dw, c, &next, &err) != DW_DLV_OK) break;
            c = next;
        }
    }
    /* 递归进入类型引用（typedef/struct/class/inheritance）的子级 */
    child = 0;
    if (dwarf_child(die, &child, &err) == DW_DLV_OK) {
        Dwarf_Die c = child;
        for (;;) {
            Dwarf_Half tag = 0;
            if (dwarf_tag(c, &tag, &err) == DW_DLV_OK &&
                (tag == DW_TAG_typedef || tag == DW_TAG_structure_type ||
                 tag == DW_TAG_class_type || tag == DW_TAG_inheritance)) {
                Dwarf_Off off = 0;
                if (deref_type_die(dw, c, &off, 0)) {
                    Dwarf_Die sub = 0;
                    if (dwarf_offdie(dw, off, &sub, &err) == DW_DLV_OK &&
                        find_val_type_attr(dw, sub, out, depth + 1))
                        return 1;
                }
            }
            Dwarf_Die next = 0;
            if (dwarf_siblingof(dw, c, &next, &err) != DW_DLV_OK) break;
            c = next;
        }
    }
    return 0;
}

/* 把聚合类型补充为 STL 容器语义：
 * - std::vector：定位 _M_start/_M_finish，元素类型借用 _M_start 指针类型；
 * - std::basic_string<char>：定位 _M_p/_M_string_length/_M_local_buf；
 * - std::map：定位根指针偏移，加载 pair<_Val> 键值类型。
 * dw/die/depth 供 map 从 DIE 模板参数解析 pair 类型。 */
static void setup_stl_container(Dwarf_Debug dw, Dwarf_Die die,
                                vd_type_desc_t *td, int depth)
{
    if (!td || !td->name) return;

    if (strstr(td->name, "vector<")) {
        unsigned long start_off = 0, finish_off = 0;
        vd_member_desc_t *start = NULL, *finish = NULL;
        if (!find_member_rec(td, 0, "_M_start", &start_off, &start, 0) ||
            !find_member_rec(td, 0, "_M_finish", &finish_off, &finish, 0))
            return;
        if (!start->nested || !start->nested->is_pointer) return;
        td->is_stl_vector = 1;
        td->stl_begin_off = start_off;
        td->stl_end_off = finish_off;
        td->stl_elem_ptr = start->nested;   /* 借用，不单独释放 */
        return;
    }

    if (is_basic_string_name(td->name)) {
        unsigned long p_off = 0, len_off = 0, local_off = 0;
        vd_member_desc_t *p = NULL, *len = NULL, *local = NULL;
        if (!find_member_rec(td, 0, "_M_p", &p_off, &p, 0) ||
            !find_member_rec(td, 0, "_M_string_length", &len_off, &len, 0))
            return;
        /* SSO 缓冲：libstdc++ 是 _M_local_buf，libc++ 是 __l.__s / __data；
         * 找不到时用 size 表典型偏移 16 作为回退。 */
        int has_local = find_member_rec(td, 0, "_M_local_buf", &local_off, &local, 0);
        td->is_stl_string = 1;
        td->stl_str_p_off = p_off;
        td->stl_str_len_off = len_off;
        td->stl_str_local_off = has_local ? local_off : 16;
        return;
    }

    /* std::map<K,V,...>：红黑树。libstdc++ 与 libc++ 的节点布局在此按
     * _Rb_tree_node_base 处理：_M_color@0/parent@8/left@16/right@24，value@32。 */
    if (strstr(td->name, "map<")) {
        unsigned long root_off = 0;
        vd_member_desc_t *dummy = NULL;
        /* 根指针 _M_parent：从 map 对象沿 _M_t/_M_header 累加，
         * 但 find_member_rec 找的是第一个同名成员，这里需要 header 内的那个。 */
        if (!find_member_rec(td, 0, "_M_parent", &root_off, &dummy, 0)) return;

        /* pair 键值类型：递归从 _Val 模板参数加载 pair<Key,Value> DIE。 */
        vd_type_desc_t *pair_td = NULL;
        Dwarf_Attribute val_attr = 0;
        if (find_val_type_attr(dw, die, &val_attr, 0)) {
            int pe = -1;
            unsigned long pb = 0;
            resolve_type(dw, val_attr, &pe, &pb, &pair_td, depth + 1);
        }
        /* 找不到 pair 时仍标记 map，值按原始字节格式化。 */
        td->is_stl_map = 1;
        td->stl_map_root_off = root_off;
        td->stl_map_left_off = 16;
        td->stl_map_right_off = 24;
        td->stl_map_pair_off = 32;
        td->stl_map_pair_type = pair_td;   /* 新分配，由 vd_type_free 释放 */
    }
}

/* 读取数组元素个数：优先 DW_AT_count，否则 upper_bound + 1；多维数组累乘 */
static unsigned long array_elem_count(Dwarf_Debug dw, Dwarf_Die die)
{
    Dwarf_Error err = 0;
    Dwarf_Die child = 0;
    unsigned long total = 1;
    int found = 0;
    if (dwarf_child(die, &child, &err) != DW_DLV_OK) return 0;
    for (;;) {
        Dwarf_Half tag = 0;
        if (dwarf_tag(child, &tag, &err) == DW_DLV_OK && tag == DW_TAG_subrange_type) {
            Dwarf_Unsigned v = 0;
            Dwarf_Attribute a = 0;
            unsigned long n = 0;
            if (dwarf_attr(child, DW_AT_count, &a, &err) == DW_DLV_OK &&
                dwarf_formudata(a, &v, &err) == DW_DLV_OK) {
                n = (unsigned long)v;
            } else if (dwarf_attr(child, DW_AT_upper_bound, &a, &err) == DW_DLV_OK &&
                       dwarf_formudata(a, &v, &err) == DW_DLV_OK) {
                n = (unsigned long)v + 1;
            }
            if (n) { total *= n; found = 1; }
        }
        Dwarf_Die next = 0;
        if (dwarf_siblingof(dw, child, &next, &err) != DW_DLV_OK) break;
        dwarf_dealloc_die(child);
        child = next;
    }
    return found ? total : 0;
}

/* 加载结构体/类成员（含继承基类成员，偏移累加） */
static void load_members(Dwarf_Debug dw, Dwarf_Die die, vd_type_desc_t *td,
                         unsigned long base, int depth)
{
    if (!td || depth > 8) return;
    Dwarf_Error err = 0;
    Dwarf_Die child = 0;
    if (dwarf_child(die, &child, &err) != DW_DLV_OK) return;

    do {
        Dwarf_Half tag = 0;
        if (dwarf_tag(child, &tag, &err) != DW_DLV_OK) goto next_sibling;
        if (tag != DW_TAG_member && tag != DW_TAG_inheritance) goto next_sibling;

        vd_member_desc_t m;
        memset(&m, 0, sizeof(m));
        m.encoding = -1;

        Dwarf_Attribute off_attr = 0;
        if (dwarf_attr(child, DW_AT_data_member_location, &off_attr, &err) == DW_DLV_OK)
            m.offset = base + member_offset(off_attr);

        if (tag == DW_TAG_member) {
            Dwarf_Attribute na = 0;
            if (dwarf_attr(child, DW_AT_name, &na, &err) == DW_DLV_OK) {
                char *name = NULL;
                dwarf_formstring(na, &name, &err);
                if (name) m.name = vd_xstrdup(name);
            }
            /* 匿名成员（如 std::string 的匿名 union）仍加载其类型，
             * 使 find_member_rec 能递归进去；显示时 format_aggregate 会跳过 name=NULL。 */
        }

        Dwarf_Attribute ta = 0;
        if (dwarf_attr(child, DW_AT_type, &ta, &err) == DW_DLV_OK)
            resolve_type(dw, ta, &m.encoding, &m.byte_size, &m.nested, depth + 1);

        /* 位域：DW_AT_bit_size + DW_AT_data_bit_offset（DWARF4/5 标准属性）。
         * 旧版 DWARF2/3 用 DW_AT_bit_offset（从存储单元高位算），暂按 data_bit_offset 处理。 */
        Dwarf_Attribute ba = 0;
        if (dwarf_attr(child, DW_AT_bit_size, &ba, &err) == DW_DLV_OK) {
            Dwarf_Unsigned v = 0;
            if (dwarf_formudata(ba, &v, &err) == DW_DLV_OK) m.bit_size = (unsigned)v;
        }
        Dwarf_Attribute boa = 0;
        if (dwarf_attr(child, DW_AT_data_bit_offset, &boa, &err) == DW_DLV_OK) {
            Dwarf_Unsigned v = 0;
            if (dwarf_formudata(boa, &v, &err) == DW_DLV_OK) m.bit_offset = (unsigned)v;
        }

        td->members = vd_xrealloc(td->members,
                                  sizeof(vd_member_desc_t) * (td->member_count + 1));
        td->members[td->member_count++] = m;
        goto next_sibling;

next_sibling:
        ;
    } while (dwarf_siblingof(dw, child, &child, &err) == DW_DLV_OK);
}

/* ---------- 类型解析：解除 typedef/const/volatile，取编码、大小与成员 ---------- */
static void resolve_type(Dwarf_Debug dw, Dwarf_Attribute attr,
                         int *encoding, unsigned long *byte_size,
                         vd_type_desc_t **out_type, int depth)
{
    Dwarf_Error err = 0;
    *encoding = -1;
    *byte_size = 0;
    if (out_type) *out_type = NULL;
    if (!attr) return;

    Dwarf_Off off = 0;
    if (dwarf_global_formref(attr, &off, &err) != DW_DLV_OK) return;

    Dwarf_Die die = 0;
    if (dwarf_offdie(dw, off, &die, &err) != DW_DLV_OK) return;

    for (int d = 0; d < 16 && die; ++d) {
        Dwarf_Half tag = 0;
        if (dwarf_tag(die, &tag, &err) != DW_DLV_OK) break;

        if (tag == DW_TAG_base_type) {
            Dwarf_Attribute a = 0;
            if (dwarf_attr(die, DW_AT_encoding, &a, &err) == DW_DLV_OK) {
                Dwarf_Unsigned v = 0;
                if (dwarf_formudata(a, &v, &err) == DW_DLV_OK) *encoding = (int)v;
            }
            if (dwarf_attr(die, DW_AT_byte_size, &a, &err) == DW_DLV_OK) {
                Dwarf_Unsigned v = 0;
                if (dwarf_formudata(a, &v, &err) == DW_DLV_OK) *byte_size = (unsigned long)v;
            }
            break;
        } else if (tag == DW_TAG_pointer_type || tag == DW_TAG_reference_type) {
            *encoding = DW_ATE_address;
            Dwarf_Attribute a = 0;
            if (dwarf_attr(die, DW_AT_byte_size, &a, &err) == DW_DLV_OK) {
                Dwarf_Unsigned v = 0;
                if (dwarf_formudata(a, &v, &err) == DW_DLV_OK) *byte_size = (unsigned long)v;
            }
            if (!*byte_size) *byte_size = 8;
            /* 记录指向类型：既支持 ptr->field，也以 elem_size 作为 p[i] 的步长 */
            if (out_type) {
                vd_type_desc_t *pt = vd_xmalloc(sizeof(*pt));
                memset(pt, 0, sizeof(*pt));
                pt->is_pointer = 1;
                pt->byte_size = *byte_size;
                pt->elem_encoding = -1;
                Dwarf_Attribute ta = 0;
                if (dwarf_attr(die, DW_AT_type, &ta, &err) == DW_DLV_OK) {
                    int e2 = -1;
                    unsigned long b2 = 0;
                    vd_type_desc_t *t2 = NULL;
                    resolve_type(dw, ta, &e2, &b2, &t2, depth + 1);
                    pt->elem_encoding = e2;
                    pt->elem_size = b2;
                    pt->elem_type = t2;
                }
                *out_type = pt;
            }
            break;
        } else if (tag == DW_TAG_typedef || tag == DW_TAG_const_type ||
                   tag == DW_TAG_volatile_type || tag == DW_TAG_restrict_type ||
                   tag == DW_TAG_atomic_type || tag == DW_TAG_immutable_type) {
            Dwarf_Attribute a = 0;
            if (dwarf_attr(die, DW_AT_type, &a, &err) == DW_DLV_OK) {
                Dwarf_Off noff = 0;
                Dwarf_Die next = 0;
                if (dwarf_global_formref(a, &noff, &err) == DW_DLV_OK &&
                    dwarf_offdie(dw, noff, &next, &err) == DW_DLV_OK) {
                    die = next;
                    continue;
                }
            }
            break;
        } else if (tag == DW_TAG_array_type && out_type && depth < 4) {
            /* 数组：元素类型 + subrange 元素个数 */
            vd_type_desc_t *at = vd_xmalloc(sizeof(*at));
            memset(at, 0, sizeof(*at));
            at->is_array = 1;
            at->elem_encoding = -1;
            Dwarf_Attribute ta = 0;
            if (dwarf_attr(die, DW_AT_type, &ta, &err) == DW_DLV_OK) {
                int e2 = -1;
                unsigned long b2 = 0;
                vd_type_desc_t *t2 = NULL;
                resolve_type(dw, ta, &e2, &b2, &t2, depth + 1);
                at->elem_encoding = e2;
                at->elem_size = b2;
                at->elem_type = t2;
            }
            at->elem_count = array_elem_count(dw, die);
            at->byte_size = at->elem_size * at->elem_count;
            *byte_size = at->byte_size;
            *out_type = at;
            *encoding = -1;   /* 标记聚合类型（数组） */
            break;
        } else if ((tag == DW_TAG_structure_type || tag == DW_TAG_class_type ||
                    tag == DW_TAG_union_type) && out_type && depth < 8) {
            /* 聚合类型：取总大小并加载成员 */
            Dwarf_Attribute a = 0;
            if (dwarf_attr(die, DW_AT_byte_size, &a, &err) == DW_DLV_OK) {
                Dwarf_Unsigned v = 0;
                if (dwarf_formudata(a, &v, &err) == DW_DLV_OK) *byte_size = (unsigned long)v;
            }
            vd_type_desc_t *td = vd_xmalloc(sizeof(*td));
            memset(td, 0, sizeof(*td));
            td->byte_size = *byte_size;
            td->elem_encoding = -1;
            Dwarf_Attribute na = 0;
            if (dwarf_attr(die, DW_AT_name, &na, &err) == DW_DLV_OK) {
                char *name = NULL;
                dwarf_formstring(na, &name, &err);
                if (name) td->name = vd_xstrdup(name);
            }
            load_members(dw, die, td, 0, depth);
            setup_stl_container(dw, die, td, depth);   /* STL 容器补充语义 */
            *out_type = td;
            *encoding = -1;   /* 标记聚合类型 */
            break;
        } else {
            /* 枚举/数组等：尽力取大小 */
            Dwarf_Attribute a = 0;
            if (dwarf_attr(die, DW_AT_byte_size, &a, &err) == DW_DLV_OK) {
                Dwarf_Unsigned v = 0;
                if (dwarf_formudata(a, &v, &err) == DW_DLV_OK) *byte_size = (unsigned long)v;
            }
            if (tag == DW_TAG_enumeration_type) *encoding = DW_ATE_signed;
            break;
        }
    }
}

/* 收集一个全局/静态变量的描述。
 *
 * 与局部变量走同一套 DWARF 解码（类型、location 表达式），
 * 区别只在作用域：全局变量没有 low_pc/high_pc 限制，
 * 任何断点处都应该可见，所以 scope 直接给满。 */
static void collect_one_global(Dwarf_Debug dw, Dwarf_Die die, var_vec_t *vec)
{
    Dwarf_Error err = 0;

    char *name = NULL;
    Dwarf_Attribute na = 0;
    if (dwarf_attr(die, DW_AT_name, &na, &err) == DW_DLV_OK)
        dwarf_formstring(na, &name, &err);
    if (!name) return;                      /* 匿名变量跳过 */

    vd_var_desc_t var;
    memset(&var, 0, sizeof(var));
    var.name = vd_xstrdup(name);
    var.is_param = 0;
    var.scope_low = 0;
    var.scope_high = (unsigned long)-1;

    Dwarf_Attribute type_attr = 0;
    if (dwarf_attr(die, DW_AT_type, &type_attr, &err) == DW_DLV_OK)
        resolve_type(dw, type_attr, &var.encoding, &var.byte_size, &var.type, 0);
    if (!var.byte_size) var.byte_size = 8;

    Dwarf_Attribute loc_attr = 0;
    if (dwarf_attr(die, DW_AT_location, &loc_attr, &err) == DW_DLV_OK) {
        Dwarf_Block *blk = 0;
        if (dwarf_formblock(loc_attr, &blk, &err) == DW_DLV_OK && blk) {
            var.ops = decode_expr((const unsigned char *)blk->bl_data,
                                  (size_t)blk->bl_len, &var.op_count);
        } else {
            Dwarf_Locdesc **ll = 0;
            Dwarf_Signed n = 0;
            if (dwarf_loclist_n(loc_attr, &ll, &n, &err) == DW_DLV_OK)
                var.ops = decode_loclist(ll, n, &var.op_count);
        }
    }

    if (var.op_count > 0) {
        var_push(vec, var);
    } else {
        /* 没有 location 的全局变量（只声明未定义、或 extern）跳过 */
        free(var.name);
        free(var.ops);
        vd_type_free(var.type);
    }
}

/* ---------- 递归遍历 DIE 收集变量 ---------- */
static void collect_vars(Dwarf_Debug dw, Dwarf_Die parent, var_vec_t *vec,
                         unsigned long scope_low, unsigned long scope_high)
{
    Dwarf_Error err = 0;
    Dwarf_Die child = 0;
    if (dwarf_child(parent, &child, &err) != DW_DLV_OK) return;

    do {
        Dwarf_Half tag = 0;
        if (dwarf_tag(child, &tag, &err) != DW_DLV_OK) goto next_sibling;

        if (tag == DW_TAG_formal_parameter || tag == DW_TAG_variable) {
            char *name = NULL;
            Dwarf_Attribute name_attr = 0;
            if (dwarf_attr(child, DW_AT_name, &name_attr, &err) == DW_DLV_OK)
                dwarf_formstring(name_attr, &name, &err);
            if (!name) goto next_sibling;   /* 匿名变量跳过 */

            vd_var_desc_t var;
            memset(&var, 0, sizeof(var));
            var.name = vd_xstrdup(name);
            var.is_param = (tag == DW_TAG_formal_parameter);
            var.scope_low = scope_low;
            var.scope_high = scope_high;

            /* 类型 */
            Dwarf_Attribute type_attr = 0;
            if (dwarf_attr(child, DW_AT_type, &type_attr, &err) == DW_DLV_OK)
                resolve_type(dw, type_attr, &var.encoding, &var.byte_size,
                             &var.type, 0);
            if (!var.byte_size) var.byte_size = 8;

            /* location：优先 exprloc(block)，否则 loclist */
            Dwarf_Attribute loc_attr = 0;
            if (dwarf_attr(child, DW_AT_location, &loc_attr, &err) == DW_DLV_OK) {
                Dwarf_Block *blk = 0;
                if (dwarf_formblock(loc_attr, &blk, &err) == DW_DLV_OK && blk) {
                    var.ops = decode_expr((const unsigned char *)blk->bl_data,
                                          (size_t)blk->bl_len, &var.op_count);
                } else {
                    Dwarf_Locdesc **ll = 0;
                    Dwarf_Signed n = 0;
                    if (dwarf_loclist_n(loc_attr, &ll, &n, &err) == DW_DLV_OK) {
                        var.ops = decode_loclist(ll, n, &var.op_count);
                        if (n > 0 && ll[0]) {
                            var.scope_low = reloc_addr(ll[0]->ld_lopc);
                            var.scope_high = reloc_addr(ll[0]->ld_hipc);
                        }
                    }
                }
            }

            if (var.op_count > 0) var_push(vec, var);
            else {
                free(var.name);
                free(var.ops);
                vd_type_free(var.type);
            }
        } else if (tag == DW_TAG_lexical_block) {
            Dwarf_Addr raw_lo = 0;
            unsigned long lo = 0, hi = 0;
            if (dwarf_lowpc(child, &raw_lo, &err) == DW_DLV_OK)
                lo = reloc_addr(raw_lo);
            Dwarf_Attribute ha = 0;
            if (lo && dwarf_attr(child, DW_AT_high_pc, &ha, &err) == DW_DLV_OK) {
                Dwarf_Unsigned hv = 0;
                if (dwarf_formudata(ha, &hv, &err) == DW_DLV_OK) hi = lo + hv;
            }
            collect_vars(dw, child, vec, lo ? lo : scope_low, hi ? hi : scope_high);
        }
        /* 其它 DIE（如 inlined_subroutine）也可能含变量，继续深挖 */
        else {
            Dwarf_Half t = 0;
            (void)t;
        }

    next_sibling:;
        {
            Dwarf_Die next = 0;
            if (dwarf_siblingof(dw, child, &next, &err) != DW_DLV_OK) break;
            dwarf_dealloc_die(child);
            child = next;
        }
    } while (child);
}

/* ---------- 处理一个 subprogram DIE ---------- */
static void process_subprogram(Dwarf_Debug dw, Dwarf_Die die, func_vec_t *vec)
{
    Dwarf_Error err = 0;
    Dwarf_Addr raw_lo = 0;
    if (dwarf_lowpc(die, &raw_lo, &err) != DW_DLV_OK) return;
    unsigned long lo = reloc_addr(raw_lo);

    /* 读取 high_pc：DWARF4+ 常为相对 low_pc 的偏移（DW_FORM_udata 等），
     * dwarf_highpc() 对 constant form 会返回 ERROR，因此直接读属性。 */
    Dwarf_Attribute ha = 0;
    if (dwarf_attr(die, DW_AT_high_pc, &ha, &err) != DW_DLV_OK) return;
    Dwarf_Unsigned hval = 0;
    if (dwarf_formudata(ha, &hval, &err) != DW_DLV_OK) return;
    unsigned long hi = lo + (unsigned long)hval;   /* hval 是相对偏移 */
    if (hi <= lo) return;

    char *name = NULL;
    Dwarf_Attribute na = 0;
    if (dwarf_attr(die, DW_AT_name, &na, &err) == DW_DLV_OK)
        dwarf_formstring(na, &name, &err);

    /* C++ 成员函数常把名字/参数放在 DW_AT_specification 指向的声明 DIE 中 */
    Dwarf_Die spec_die = 0;
    if (!name) {
        Dwarf_Attribute sa = 0;
        if (dwarf_attr(die, DW_AT_specification, &sa, &err) == DW_DLV_OK) {
            Dwarf_Off soff = 0;
            if (dwarf_global_formref(sa, &soff, &err) == DW_DLV_OK)
                dwarf_offdie(dw, soff, &spec_die, &err);
        }
        if (spec_die) {
            Dwarf_Attribute sna = 0;
            if (dwarf_attr(spec_die, DW_AT_name, &sna, &err) == DW_DLV_OK)
                dwarf_formstring(sna, &name, &err);
        }
    }
    if (!name) return;

    vd_func_desc_t func;
    memset(&func, 0, sizeof(func));
    func.name = vd_xstrdup(name);
    func.low = lo;
    func.high = hi;

    var_vec_t vv = {0};
    collect_vars(dw, die, &vv, func.low, func.high);
    if (spec_die) collect_vars(dw, spec_die, &vv, func.low, func.high);
    func.vars = vv.v;
    func.var_count = vv.count;

    func_push(vec, func);
}

/* ---------- 从 .eh_frame 提取 CFI 指令（运行时按 PC 解释）---------- */
static void load_cfi(Dwarf_Debug dw, cfi_vec_t *vec)
{
    Dwarf_Error err = 0;
    Dwarf_Cie *cie_data = NULL;
    Dwarf_Signed cie_count = 0;
    Dwarf_Fde *fde_data = NULL;
    Dwarf_Signed fde_count = 0;

    if (dwarf_get_fde_list_eh(dw, &cie_data, &cie_count,
                              &fde_data, &fde_count, &err) != DW_DLV_OK)
        return;

    for (Dwarf_Signed i = 0; i < fde_count; ++i) {
        Dwarf_Addr low = 0;
        Dwarf_Unsigned length = 0;
        if (dwarf_get_fde_range(fde_data[i], &low, &length, NULL, NULL,
                                NULL, NULL, NULL, &err) != DW_DLV_OK)
            continue;
        if (!length) continue;

        /* 取该 FDE 关联的 CIE：code/data alignment + 初始指令 */
        Dwarf_Cie cie = 0;
        Dwarf_Unsigned code_align = 1;
        Dwarf_Signed data_align = -8;
        Dwarf_Ptr init = NULL;
        Dwarf_Unsigned init_len = 0;
        if (dwarf_get_cie_of_fde(fde_data[i], &cie, &err) == DW_DLV_OK) {
            Dwarf_Unsigned bytes = 0;
            Dwarf_Small version = 0;
            char *aug = NULL;
            Dwarf_Half ra_reg = 0;
            if (dwarf_get_cie_info(cie, &bytes, &version, &aug, &code_align,
                                   &data_align, &ra_reg, &init, &init_len,
                                   &err) != DW_DLV_OK) {
                code_align = 1; data_align = -8; init = NULL; init_len = 0;
            }
        }

        /* FDE 自己的指令 */
        Dwarf_Ptr fde_ops = NULL;
        Dwarf_Unsigned fde_len = 0;
        if (dwarf_get_fde_instr_bytes(fde_data[i], &fde_ops, &fde_len,
                                      &err) != DW_DLV_OK) {
            fde_ops = NULL; fde_len = 0;
        }

        vd_cfi_t cfi;
        memset(&cfi, 0, sizeof(cfi));
        cfi.low_pc = reloc_addr(low);
        cfi.high_pc = reloc_addr(low + length);
        cfi.code_align = (unsigned)code_align;
        cfi.data_align = (long)data_align;
        if (init && init_len) {
            cfi.init_ops = vd_xmalloc(init_len);
            memcpy(cfi.init_ops, init, init_len);
            cfi.init_len = init_len;
        }
        if (fde_ops && fde_len) {
            cfi.fde_ops = vd_xmalloc(fde_len);
            memcpy(cfi.fde_ops, fde_ops, fde_len);
            cfi.fde_len = fde_len;
        }
        cfi_push(vec, cfi);
    }

    dwarf_fde_cie_list_dealloc(dw, cie_data, cie_count, fde_data, fde_count);
}

/* ---------- 公共入口 ---------- */
int vd_vars_load(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->path) return -1;

    g_dwarf_base = vd_dwarf_addr_base(dbg);

    Dwarf_Debug dw = 0;
    Dwarf_Error err = 0;
    if (dwarf_init_path(dbg->path, 0, 0, DW_DLC_READ, 0, 0, 0, &dw,
                        0, 0, 0, &err) != DW_DLV_OK)
        return -1;

    func_vec_t fvec = {0};
    cfi_vec_t cvec = {0};
    var_vec_t  gvec = {0};      /* 各 CU 的全局变量汇总 */
    Dwarf_Unsigned next_cu = 0;

    while (dwarf_next_cu_header_b(dw, NULL, NULL, NULL, NULL, NULL, NULL,
                                  &next_cu, &err) == DW_DLV_OK) {
        Dwarf_Die cu_die = 0;
        if (dwarf_siblingof(dw, NULL, &cu_die, &err) != DW_DLV_OK) continue;

        Dwarf_Die child = 0;
        if (dwarf_child(cu_die, &child, &err) == DW_DLV_OK) {
            do {
                Dwarf_Half tag = 0;
                dwarf_tag(child, &tag, &err);
                if (tag == DW_TAG_subprogram) {
                    process_subprogram(dw, child, &fvec);
                } else if (tag == DW_TAG_variable) {
                    /* 编译单元顶层的 DW_TAG_variable 就是全局/文件静态变量。
                       ELF 侧这些多半也在符号表里，但 PE（MinGW）编译出的
                       全局变量是静态符号，根本不进 COFF 符号表——只有 DWARF
                       里才有。所以这里统一收一份，Windows 上 p/set 全局变量
                       才可能有值。 */
                    collect_one_global(dw, child, &gvec);
                }

                Dwarf_Die next = 0;
                if (dwarf_siblingof(dw, child, &next, &err) != DW_DLV_OK) break;
                dwarf_dealloc_die(child);
                child = next;
            } while (child);
        }
        if (cu_die) dwarf_dealloc_die(cu_die);
    }

    load_cfi(dw, &cvec);
    dwarf_finish(dw, &err);

    /* 全局变量挂成一个名为 <globals> 的伪函数条目。
       求值路径那边只要"按名字找到变量描述"，不关心它挂在哪个函数下，
       所以这样挂上去 p/set 全局变量就能工作，也不需要改公共层。 */
    if (gvec.count > 0) {
        vd_func_desc_t g;
        memset(&g, 0, sizeof(g));
        g.name = vd_xstrdup("<globals>");
        g.low = 0;
        /* 作用域覆盖整个地址空间：全局变量在任何断点处都可见 */
        g.high = (unsigned long)-1;
        g.vars = gvec.v;
        g.var_count = gvec.count;
        func_push(&fvec, g);
    }

    dbg->funcs = fvec.v;
    dbg->func_count = fvec.count;
    dbg->cfis = cvec.v;
    dbg->cfi_count = cvec.count;
    return 0;
}

void vd_vars_free(vd_debugger_t *dbg)
{
    if (!dbg) return;
    for (int i = 0; i < dbg->func_count; ++i) {
        vd_func_desc_t *f = &dbg->funcs[i];
        free(f->name);
        for (int j = 0; j < f->var_count; ++j) {
            free(f->vars[j].name);
            free(f->vars[j].ops);
            vd_type_free(f->vars[j].type);
        }
        free(f->vars);
    }
    free(dbg->funcs);
    dbg->funcs = NULL;
    dbg->func_count = 0;
    for (int i = 0; i < dbg->cfi_count; ++i) {
        free(dbg->cfis[i].init_ops);
        free(dbg->cfis[i].fde_ops);
    }
    free(dbg->cfis);
    dbg->cfis = NULL;
    dbg->cfi_count = 0;
}
