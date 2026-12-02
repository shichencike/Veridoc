/*
 * breakpoint_common.c - 断点管理公共逻辑（平台无关）
 *
 * 断点的插入/移除/激活逻辑是通用的，只有“读写进程内存一个字”依赖平台，
 * 这部分通过 vd_platform_read_word / vd_platform_write_word 回调。
 */
#include "internal.h"

void vd_bp_common_init(vd_debugger_t *dbg)
{
    dbg->bps = NULL;
    dbg->bp_count = 0;
    dbg->bp_cap = 0;
}

void vd_bp_common_free(vd_debugger_t *dbg)
{
    for (int i = 0; i < dbg->bp_count; ++i) {
        free(dbg->bps[i].location);
        free(dbg->bps[i].condition);
    }
    free(dbg->bps);
    dbg->bps = NULL;
    dbg->bp_count = dbg->bp_cap = 0;
}

vd_breakpoint_t *vd_bp_common_find_by_addr(vd_debugger_t *dbg, unsigned long long addr)
{
    for (int i = 0; i < dbg->bp_count; ++i)
        if (dbg->bps[i].addr == addr && dbg->bps[i].enabled)
            return &dbg->bps[i];
    return NULL;
}

int vd_bp_common_insert(vd_debugger_t *dbg, unsigned long long addr, const char *location)
{
    if (vd_bp_common_find_by_addr(dbg, addr)) return 0;

    if (dbg->bp_count >= dbg->bp_cap) {
        int cap = dbg->bp_cap ? dbg->bp_cap * 2 : 8;
        dbg->bps = vd_xrealloc(dbg->bps, sizeof(vd_breakpoint_t) * cap);
        dbg->bp_cap = cap;
    }

    vd_breakpoint_t *bp = &dbg->bps[dbg->bp_count];
    memset(bp, 0, sizeof(*bp));
    bp->addr = addr;
    bp->enabled = 1;
    bp->activated = 0;
    bp->location = location ? vd_xstrdup(location) : NULL;

    /* 进程已启动则立即激活（写入 INT3） */
    if (dbg->running) {
        unsigned long long word;
        if (vd_platform_read_word(dbg, addr, &word) == 0) {
            bp->orig_byte = word & 0xff;
            vd_platform_write_word(dbg, addr, (word & ~0xffULL) | 0xccULL);
            bp->activated = 1;
        }
    }
    ++dbg->bp_count;
    return 0;
}

int vd_bp_common_remove(vd_debugger_t *dbg, int number)
{
    if (number < 1 || number > dbg->bp_count) return -1;
    vd_breakpoint_t *bp = &dbg->bps[number - 1];

    if (dbg->running && bp->enabled && bp->activated) {
        unsigned long long word;
        if (vd_platform_read_word(dbg, bp->addr, &word) == 0)
            vd_platform_write_word(dbg, bp->addr,
                                   (word & ~0xffULL) | (bp->orig_byte & 0xffULL));
    }

    free(bp->location);
    free(bp->condition);
    memmove(&dbg->bps[number - 1], &dbg->bps[number],
            sizeof(vd_breakpoint_t) * (dbg->bp_count - number));
    --dbg->bp_count;
    return 0;
}

void vd_bp_restore_byte(vd_debugger_t *dbg, vd_breakpoint_t *bp)
{
    unsigned long long word;
    /* 没写过 int3 就谈不上恢复。orig_byte 在从未激活时是 0，
       贸然写回会把目标地址的首字节清成 0x00，直接把指令改坏。 */
    if (!bp || !bp->activated) return;
    if (vd_platform_read_word(dbg, bp->addr, &word) != 0) return;
    word = (word & ~0xffULL) | (bp->orig_byte & 0xffULL);
    vd_platform_write_word(dbg, bp->addr, word);
    bp->activated = 0;
}

void vd_bp_insert_byte(vd_debugger_t *dbg, vd_breakpoint_t *bp)
{
    unsigned long long word;
    /* 禁用的断点绝不能写回 0xcc。continue/step/stepi 在越过断点后都会
       调用本函数重布，若不在这里拦一道，"disable 之后继续"会立刻又停在
       同一个位置——用户看到的是 disable 完全没生效。 */
    if (!bp || !bp->enabled) return;
    if (vd_platform_read_word(dbg, bp->addr, &word) != 0) return;
    vd_platform_write_word(dbg, bp->addr, (word & ~0xffULL) | 0xccULL);
    bp->activated = 1;
}

int vd_bp_activate_all(vd_debugger_t *dbg)
{
    if (!dbg->running) return -1;
    for (int i = 0; i < dbg->bp_count; ++i) {
        vd_breakpoint_t *bp = &dbg->bps[i];
        if (!bp->enabled || bp->activated) continue;
        /* PIE/PE：若断点在 run 前设置（存相对地址），用基址重算 */
        if (bp->rel_addr != 0 && dbg->load_base != 0)
            bp->addr = bp->rel_addr + dbg->load_base;
        unsigned long long word;
        if (vd_platform_read_word(dbg, bp->addr, &word) != 0) continue;
        bp->orig_byte = word & 0xff;
        vd_platform_write_word(dbg, bp->addr, (word & ~0xffULL) | 0xccULL);
        bp->activated = 1;
    }
    return 0;
}

int vd_bp_disable_all(vd_debugger_t *dbg)
{
    if (!dbg->running) return -1;
    for (int i = 0; i < dbg->bp_count; ++i) {
        vd_breakpoint_t *bp = &dbg->bps[i];
        if (bp->enabled && bp->activated) vd_bp_restore_byte(dbg, bp);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* 监视点公共管理（数据断点）                                         */
/* ------------------------------------------------------------------ */

void vd_watch_common_init(vd_debugger_t *dbg)
{
    dbg->watches = NULL;
    dbg->watch_count = 0;
    dbg->watch_cap = 0;
}

void vd_watch_common_free(vd_debugger_t *dbg)
{
    for (int i = 0; i < dbg->watch_count; ++i)
        free(dbg->watches[i].expr);
    free(dbg->watches);
    dbg->watches = NULL;
    dbg->watch_count = dbg->watch_cap = 0;
}

int vd_watch_common_add(vd_debugger_t *dbg, unsigned long long addr,
                        unsigned long size, int type, const char *expr)
{
    if (!dbg || !expr) return -1;
    if (dbg->watch_count >= 4) return -1;   /* 硬件只有 DR0-DR3 四个地址寄存器 */

    for (int i = 0; i < dbg->watch_count; ++i)
        if (dbg->watches[i].addr == addr) return -1;   /* 同一地址已监视 */

    if (size != 1 && size != 2 && size != 4 && size != 8) size = 4;
    if (type < 0 || type > 2) type = 0;

    if (dbg->watch_count >= dbg->watch_cap) {
        int cap = dbg->watch_cap ? dbg->watch_cap * 2 : 4;
        dbg->watches = vd_xrealloc(dbg->watches, sizeof(vd_watchpoint_t) * cap);
        dbg->watch_cap = cap;
    }

    vd_watchpoint_t *w = &dbg->watches[dbg->watch_count];
    memset(w, 0, sizeof(*w));
    w->addr = addr;
    w->size = size;
    w->type = type;
    w->enabled = 1;
    w->expr = vd_xstrdup(expr);
    w->dr = -1;

    /* 分配一个空闲调试寄存器 */
    int used[4] = { 0, 0, 0, 0 };
    for (int i = 0; i < dbg->watch_count; ++i)
        if (dbg->watches[i].dr >= 0 && dbg->watches[i].dr < 4)
            used[dbg->watches[i].dr] = 1;
    for (int d = 0; d < 4; ++d) {
        if (!used[d]) { w->dr = d; break; }
    }
    if (w->dr < 0) { free(w->expr); return -1; }

    if (dbg->running &&
        vd_platform_set_debug_reg(dbg, w->dr, addr, size, type) != 0) {
        free(w->expr);
        w->dr = -1;
        return -1;
    }

    ++dbg->watch_count;
    return 0;
}

int vd_watch_common_remove(vd_debugger_t *dbg, int number)
{
    if (number < 1 || number > dbg->watch_count) return -1;
    vd_watchpoint_t *w = &dbg->watches[number - 1];
    if (dbg->running && w->dr >= 0)
        vd_platform_clear_debug_reg(dbg, w->dr);
    free(w->expr);
    memmove(&dbg->watches[number - 1], &dbg->watches[number],
            sizeof(vd_watchpoint_t) * (dbg->watch_count - number));
    --dbg->watch_count;
    return 0;
}

vd_watchpoint_t *vd_watch_common_find_by_dr(vd_debugger_t *dbg, int dr)
{
    for (int i = 0; i < dbg->watch_count; ++i)
        if (dbg->watches[i].enabled && dbg->watches[i].dr == dr)
            return &dbg->watches[i];
    return NULL;
}

void vd_watch_clear_all(vd_debugger_t *dbg)
{
    if (!dbg) return;
    if (dbg->running) {
        for (int i = 0; i < dbg->watch_count; ++i)
            if (dbg->watches[i].dr >= 0)
                vd_platform_clear_debug_reg(dbg, dbg->watches[i].dr);
    }
    vd_watch_common_free(dbg);
}

/* ---- 捕获点（信号 / 异常断点）---- */

void vd_catch_common_init(vd_debugger_t *dbg)
{
    dbg->catches = NULL;
    dbg->catch_count = 0;
    dbg->catch_cap = 0;
}

void vd_catch_common_free(vd_debugger_t *dbg)
{
    for (int i = 0; i < dbg->catch_count; ++i) free(dbg->catches[i].name);
    free(dbg->catches);
    dbg->catches = NULL;
    dbg->catch_count = dbg->catch_cap = 0;
}

int vd_catch_common_has(vd_debugger_t *dbg, int signo)
{
    if (!dbg) return 0;
    for (int i = 0; i < dbg->catch_count; ++i)
        if (dbg->catches[i].enabled && dbg->catches[i].signo == signo)
            return 1;
    return 0;
}

void vd_catch_common_hit(vd_debugger_t *dbg, int signo)
{
    if (!dbg) return;
    for (int i = 0; i < dbg->catch_count; ++i)
        if (dbg->catches[i].enabled && dbg->catches[i].signo == signo)
            ++dbg->catches[i].hit_count;
}

int vd_catch_common_add(vd_debugger_t *dbg, int signo, const char *name)
{
    if (!dbg || signo <= 0) return -1;
    if (vd_catch_common_has(dbg, signo)) return 0;

    if (dbg->catch_count >= dbg->catch_cap) {
        int cap = dbg->catch_cap ? dbg->catch_cap * 2 : 4;
        dbg->catches = vd_xrealloc(dbg->catches, sizeof(vd_catchpoint_t) * cap);
        dbg->catch_cap = cap;
    }
    vd_catchpoint_t *c = &dbg->catches[dbg->catch_count];
    memset(c, 0, sizeof(*c));
    c->signo = signo;
    c->enabled = 1;
    c->name = vd_xstrdup(name ? name : vd_signal_name(signo));
    ++dbg->catch_count;
    return 0;
}

int vd_catch_common_remove(vd_debugger_t *dbg, int number)
{
    if (!dbg || number < 1 || number > dbg->catch_count) return -1;
    vd_catchpoint_t *c = &dbg->catches[number - 1];
    free(c->name);
    memmove(&dbg->catches[number - 1], &dbg->catches[number],
            sizeof(vd_catchpoint_t) * (dbg->catch_count - number));
    --dbg->catch_count;
    return 0;
}
