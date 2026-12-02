/*
 * inject_win.c - Windows 侧注入原语
 *
 * 编排逻辑（写桩、跳转、读回结果）在 src/inject_common.c；
 * 这里只提供四件和目标系统强相关的事：
 *   - 在目标进程里申请/释放可写内存（VirtualAllocEx / VirtualFreeEx）
 *   - 找到目标进程里 LoadLibraryW 的真实地址（ASLR 下和本进程不同）
 *   - 把路径转成 UTF-16
 */
#include "internal.h"
#include "veridoc.h"

#include <stdio.h>
#include <string.h>
#include <tlhelp32.h>

unsigned long long vd_inject_alloc(vd_debugger_t *dbg, size_t len)
{
    if (!dbg || !dbg->h_process) return 0;
    void *p = VirtualAllocEx(dbg->h_process, NULL, len,
                             MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    return (unsigned long long)(ULONG_PTR)p;
}

void vd_inject_free(vd_debugger_t *dbg, unsigned long long addr, size_t len)
{
    (void)len;
    if (!dbg || !dbg->h_process || !addr) return;
    VirtualFreeEx(dbg->h_process, (LPVOID)(ULONG_PTR)addr, 0, MEM_RELEASE);
}

/* 目标进程里 LoadLibraryW 的地址。
 * 本进程 kernel32 基址 → LoadLibraryW 的 RVA；
 * 目标进程 kernel32 基址（Toolhelp 快照）→ 基址 + RVA。
 * ASLR 会让两边基址不同，所以必须这么算。 */
unsigned long long vd_inject_loadlib_addr(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->process_id) return 0;

    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!k32) return 0;
    FARPROC llw = GetProcAddress(k32, "LoadLibraryW");
    if (!llw) return 0;
    unsigned long long rva = (unsigned long long)(ULONG_PTR)llw
                           - (unsigned long long)(ULONG_PTR)k32;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, dbg->process_id);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    MODULEENTRY32W me;
    memset(&me, 0, sizeof(me));
    me.dwSize = sizeof(me);

    unsigned long long base = 0;
    if (Module32FirstW(snap, &me)) {
        do {
            if (_wcsicmp(me.szModule, L"kernel32.dll") == 0) {
                base = (unsigned long long)(ULONG_PTR)me.modBaseAddr;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);

    return base ? base + rva : 0;
}

/* 路径 → UTF-16LE，写进上面申请的远程内存块 */
size_t vd_inject_path_to_wide(const char *path, void *buf, size_t buf_bytes)
{
    if (!path || !buf || buf_bytes < sizeof(wchar_t)) return 0;
    int cap = (int)(buf_bytes / sizeof(wchar_t));
    int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, (wchar_t *)buf, cap);
    return n > 0 ? (size_t)n : 0;
}

/* 裸续跑：不经过 vd_continue 的"先越过断点"处理，直接放行到下一次停止。
 *
 * 注入时刚把 rip 改到桩上，vd_continue 会看到"rip 处有断点"并单步越过，
 * 等于把这次的 rip 改动抹掉，桩根本不会执行。
 * 这里用 DBG_CONTINUE 让目标按原事件码跑，桩尾的 int3 会以
 * EXCEPTION_BREAKPOINT 事件回来。 */
vd_status_t vd_inject_continue(vd_debugger_t *dbg, unsigned long long *out_rax)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;

    DEBUG_EVENT *de = (DEBUG_EVENT *)dbg->debug_event;
    if (!de) return VD_ERR_STATE;

    if (!ContinueDebugEvent(de->dwProcessId, de->dwThreadId, DBG_CONTINUE))
        return VD_ERR_SYSCALL;

    if (vd_wait(dbg) != VD_OK) return VD_ERR_SYSCALL;

    if (out_rax) {
        vd_regs_t r;
        if (vd_get_regs(dbg, &r) == VD_OK) *out_rax = r.rax;
    }
    return VD_OK;
}
