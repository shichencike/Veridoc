/*
 * disasm_capstone.c - 基于 Capstone 的统一反汇编实现（跨平台）
 *
 * Capstone 在 Linux / Windows / Android(Termux) 上都有可用构建，
 * 用它替换 libopcodes/binutils，消除平台间反汇编后端的差异。
 */
#include "internal.h"

#ifndef VD_NO_CAPSTONE

#include <capstone/capstone.h>

/* 根据编译目标选择架构 */
#if defined(__aarch64__) || defined(_M_ARM64)
#  define VD_CS_ARCH CS_ARCH_ARM64
#  define VD_CS_MODE CS_MODE_LITTLE_ENDIAN
#elif defined(__arm__) || defined(_M_ARM)
#  define VD_CS_ARCH CS_ARCH_ARM
#  define VD_CS_MODE CS_MODE_ARM
#else
#  define VD_CS_ARCH CS_ARCH_X86
#  define VD_CS_MODE CS_MODE_64
#endif

vd_status_t vd_disassemble(const vd_debugger_t *dbg, unsigned long long addr,
                           size_t max_bytes, char **out)
{
    if (!dbg || !out) return VD_ERR_INVAL;
    *out = NULL;
    if (max_bytes == 0) max_bytes = 32;

    /* 从被调试进程读取指令字节 */
    unsigned char code[256];
    if (max_bytes > sizeof(code)) max_bytes = sizeof(code);
    if (vd_read_mem(dbg, addr, code, max_bytes) != VD_OK)
        return VD_ERR_SYSCALL;

    csh handle;
    if (cs_open(VD_CS_ARCH, VD_CS_MODE, &handle) != CS_ERR_OK)
        return VD_ERR_SYSCALL;

    size_t cap = 1024, len = 0;
    char *buf = vd_xmalloc(cap);
    buf[0] = '\0';

    cs_insn *insn;
    size_t count = cs_disasm(handle, code, max_bytes,
                             (uint64_t)addr, 0, &insn);
    for (size_t i = 0; i < count; ++i) {
        char line[256];
        int n = snprintf(line, sizeof(line), "  0x%llx:  %-10s %s\n",
                         (unsigned long long)insn[i].address,
                         insn[i].mnemonic, insn[i].op_str);
        if (n < 0) continue;
        if (len + n + 1 > cap) {
            while (len + n + 1 > cap) cap *= 2;
            buf = vd_xrealloc(buf, cap);
        }
        memcpy(buf + len, line, n);
        len += n;
    }
    buf[len] = '\0';
    if (count) cs_free(insn, count);
    cs_close(&handle);

    *out = buf;
    return VD_OK;
}

#else /* VD_NO_CAPSTONE */

vd_status_t vd_disassemble(const vd_debugger_t *dbg, unsigned long long addr,
                           size_t max_bytes, char **out)
{
    (void)max_bytes;
    if (!out) return VD_ERR_INVAL;
    *out = vd_xstrdup("<反汇编不可用：未编译 Capstone 支持>");
    (void)dbg; (void)addr;
    return VD_ERR_NOTFOUND;
}

#endif /* VD_NO_CAPSTONE */
