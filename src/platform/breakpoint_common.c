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
    if (vd_platform_read_word(dbg, bp->addr, &word) != 0) return;
    word = (word & ~0xffULL) | (bp->orig_byte & 0xffULL);
    vd_platform_write_word(dbg, bp->addr, word);
    bp->activated = 0;
}

void vd_bp_insert_byte(vd_debugger_t *dbg, vd_breakpoint_t *bp)
{
    unsigned long long word;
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
