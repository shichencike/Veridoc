/* breakpoint.c - 软件断点管理（INT3, 0xCC） */
#include "internal.h"

#include <errno.h>
#include <sys/ptrace.h>

int vd_bp_init(vd_debugger_t *dbg)
{
    if (!dbg) return -1;
    dbg->bps = NULL;
    dbg->bp_count = 0;
    dbg->bp_cap = 0;
    return 0;
}

void vd_bp_free(vd_debugger_t *dbg)
{
    if (!dbg) return;
    for (int i = 0; i < dbg->bp_count; ++i) free(dbg->bps[i].location);
    free(dbg->bps);
    dbg->bps = NULL;
    dbg->bp_count = dbg->bp_cap = 0;
}

vd_breakpoint_t *vd_bp_find_by_addr(vd_debugger_t *dbg, unsigned long addr)
{
    if (!dbg) return NULL;
    for (int i = 0; i < dbg->bp_count; ++i)
        if (dbg->bps[i].addr == addr && dbg->bps[i].enabled)
            return &dbg->bps[i];
    return NULL;
}

int vd_bp_insert(vd_debugger_t *dbg, unsigned long addr, const char *location)
{
    if (!dbg) return -1;

    /* 重复断点 */
    if (vd_bp_find_by_addr(dbg, addr)) return 0;

    if (dbg->bp_count >= dbg->bp_cap) {
        int cap = dbg->bp_cap ? dbg->bp_cap * 2 : 8;
        dbg->bps = vd_xrealloc(dbg->bps, sizeof(vd_breakpoint_t) * cap);
        dbg->bp_cap = cap;
    }

    vd_breakpoint_t *bp = &dbg->bps[dbg->bp_count];
    bp->addr = addr;
    bp->enabled = 1;
    bp->activated = 0;
    bp->hit_count = 0;
    bp->location = location ? vd_xstrdup(location) : NULL;

    /* 读取原始字节并写入 INT3 —— 仅在进程已启动时，否则延迟到 run 时激活 */
    bp->orig_byte = 0;
    if (dbg->pid > 0) {
        errno = 0;
        long word = ptrace(PTRACE_PEEKTEXT, dbg->pid, (void *)addr, NULL);
        if (word != -1 || errno == 0) {
            bp->orig_byte = (unsigned long)(word & 0xff);
            ptrace(PTRACE_POKETEXT, dbg->pid, (void *)addr,
                   (void *)((word & ~0xffL) | 0xccL));
            bp->activated = 1;
        }
    }

    ++dbg->bp_count;
    return 0;
}

int vd_bp_remove(vd_debugger_t *dbg, int number)
{
    if (!dbg || number < 1 || number > dbg->bp_count) return -1;
    vd_breakpoint_t *bp = &dbg->bps[number - 1];

    /* 恢复原始字节 */
    if (dbg->pid > 0 && bp->enabled && bp->orig_byte) {
        errno = 0;
        long word = ptrace(PTRACE_PEEKTEXT, dbg->pid, (void *)bp->addr, NULL);
        if (word != -1 || errno == 0) {
            ptrace(PTRACE_POKETEXT, dbg->pid, (void *)bp->addr,
                   (void *)((word & ~0xffL) | (bp->orig_byte & 0xff)));
        }
    }

    free(bp->location);
    memmove(&dbg->bps[number - 1], &dbg->bps[number],
            sizeof(vd_breakpoint_t) * (dbg->bp_count - number));
    --dbg->bp_count;
    return 0;
}

int vd_bp_enable_all(vd_debugger_t *dbg)
{
    if (!dbg || dbg->pid <= 0) return -1;
    for (int i = 0; i < dbg->bp_count; ++i) {
        vd_breakpoint_t *bp = &dbg->bps[i];
        if (bp->enabled) continue;
        errno = 0;
        long word = ptrace(PTRACE_PEEKTEXT, dbg->pid, (void *)bp->addr, NULL);
        if (word == -1 && errno) continue;
        bp->orig_byte = word & 0xff;
        ptrace(PTRACE_POKETEXT, dbg->pid, (void *)bp->addr,
               (void *)((word & ~0xffL) | 0xccL));
        bp->enabled = 1;
    }
    return 0;
}

int vd_bp_disable_all(vd_debugger_t *dbg)
{
    if (!dbg || dbg->pid <= 0) return -1;
    for (int i = 0; i < dbg->bp_count; ++i) {
        vd_breakpoint_t *bp = &dbg->bps[i];
        if (!bp->enabled) continue;
        errno = 0;
        long word = ptrace(PTRACE_PEEKTEXT, dbg->pid, (void *)bp->addr, NULL);
        if (word == -1 && errno) continue;
        ptrace(PTRACE_POKETEXT, dbg->pid, (void *)bp->addr,
               (void *)((word & ~0xffL) | (bp->orig_byte & 0xff)));
        bp->enabled = 0;
    }
    return 0;
}

int vd_bp_restore_all(vd_debugger_t *dbg)
{
    return vd_bp_disable_all(dbg);
}

/* 进程启动后，把尚未激活的断点写入进程内存 */
int vd_bp_activate_all(vd_debugger_t *dbg)
{
    if (!dbg || dbg->pid <= 0) return -1;
    for (int i = 0; i < dbg->bp_count; ++i) {
        vd_breakpoint_t *bp = &dbg->bps[i];
        if (!bp->enabled || bp->activated) continue;
        /* PIE：若断点在 run 前设置（存的是相对地址），此处用基址重算 */
        if (bp->rel_addr != 0 && dbg->load_base != 0)
            bp->addr = bp->rel_addr + dbg->load_base;
        errno = 0;
        long word = ptrace(PTRACE_PEEKTEXT, dbg->pid, (void *)bp->addr, NULL);
        if (word == -1 && errno) continue;
        bp->orig_byte = (unsigned long)(word & 0xff);
        ptrace(PTRACE_POKETEXT, dbg->pid, (void *)bp->addr,
               (void *)((word & ~0xffL) | 0xccL));
        bp->activated = 1;
    }
    return 0;
}
