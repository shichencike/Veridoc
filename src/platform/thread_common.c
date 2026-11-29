/*
 * Veridoc — 线程表公共管理
 *
 * 线程表不与任何具体平台绑定：POSIX 的 tid 与 Windows 的线程 ID 都落在
 * 同一个 vd_thread_t.tid 字段里。各平台后端负责在收到创建/退出事件时
 * 调用 vd_thread_add / vd_thread_remove，公共层只维护顺序与焦点索引。
 */
#include "internal.h"

#include <string.h>

void vd_thread_common_init(vd_debugger_t *dbg)
{
    if (!dbg) return;
    dbg->threads = NULL;
    dbg->thread_count = 0;
    dbg->thread_cap = 0;
    dbg->cur_thread = -1;
    dbg->all_stop = 0;
}

void vd_thread_common_free(vd_debugger_t *dbg)
{
    if (!dbg) return;
    free(dbg->threads);
    dbg->threads = NULL;
    dbg->thread_count = 0;
    dbg->thread_cap = 0;
    dbg->cur_thread = -1;
    dbg->all_stop = 0;
}

int vd_thread_find(vd_debugger_t *dbg, long long tid)
{
    if (!dbg) return -1;
    for (int i = 0; i < dbg->thread_count; ++i)
        if (dbg->threads[i].tid == tid) return i;
    return -1;
}

/* 追加一个线程；已存在则直接返回其索引。返回索引，失败返回 -1 */
int vd_thread_add(vd_debugger_t *dbg, long long tid)
{
    if (!dbg || tid <= 0) return -1;

    int exist = vd_thread_find(dbg, tid);
    if (exist >= 0) return exist;

    if (dbg->thread_count >= dbg->thread_cap) {
        int cap = dbg->thread_cap ? dbg->thread_cap * 2 : 8;
        vd_thread_t *p = realloc(dbg->threads, (size_t)cap * sizeof(*p));
        if (!p) return -1;
        dbg->threads = p;
        dbg->thread_cap = cap;
    }

    int idx = dbg->thread_count++;
    memset(&dbg->threads[idx], 0, sizeof(dbg->threads[idx]));
    dbg->threads[idx].tid = tid;
    dbg->threads[idx].started = 0;

    if (dbg->cur_thread < 0) dbg->cur_thread = idx;
    return idx;
}

/* 移除线程；若移除的是焦点线程则把焦点顺移到表中第一个 */
int vd_thread_remove(vd_debugger_t *dbg, long long tid)
{
    if (!dbg) return -1;
    int idx = vd_thread_find(dbg, tid);
    if (idx < 0) return -1;

    vd_thread_t *cur = vd_thread_current(dbg);
    long long cur_tid = cur ? cur->tid : 0;

    memmove(&dbg->threads[idx], &dbg->threads[idx + 1],
            (size_t)(dbg->thread_count - idx - 1) * sizeof(vd_thread_t));
    dbg->thread_count--;

    /* 重新定位焦点 */
    dbg->cur_thread = -1;
    if (dbg->thread_count > 0) {
        int ni = (idx < dbg->thread_count) ? idx : dbg->thread_count - 1;
        int keep = vd_thread_find(dbg, cur_tid);
        dbg->cur_thread = (keep >= 0) ? keep : ni;
        dbg->pid = dbg->threads[dbg->cur_thread].tid;
    } else {
        dbg->pid = -1;
    }
    return 0;
}

vd_thread_t *vd_thread_current(vd_debugger_t *dbg)
{
    if (!dbg || dbg->cur_thread < 0 || dbg->cur_thread >= dbg->thread_count)
        return NULL;
    return &dbg->threads[dbg->cur_thread];
}

/* 选择线程（1 起编号）。POSIX 端 all-stop 后所有线程均已停止；
   Windows 端 GetThreadContext 可读取任意线程上下文。 */
int vd_thread_select(vd_debugger_t *dbg, int number)
{
    if (!dbg || number < 1 || number > dbg->thread_count) return -1;
    if (!dbg->running) return -1;

    int idx = number - 1;
    dbg->cur_thread = idx;
    dbg->pid = dbg->threads[idx].tid;
    /* 焦点变了，之前按旧线程缓存的栈帧上下文必须失效 */
    vd_frame_reset(dbg);
    return 0;
}
