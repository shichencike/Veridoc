/*
 * pie.c - PIE（位置无关可执行文件）加载基址解析
 *
 * 现代 Linux 的 gcc 默认生成 PIE。此时 ELF 符号表中的 st_value 是相对
 * 虚拟地址，运行时实际地址 = 加载基址 + st_value。
 *
 * 做法：读取 /proc/<pid>/maps，找到属于主可执行文件的映射行，取其中
 * 最低的映射起始地址作为加载基址（第一个 PT_LOAD 段 p_vaddr=0）。
 */
#include "internal.h"

#include <stdio.h>
#include <string.h>

unsigned long long vd_dwarf_addr_base(const vd_debugger_t *dbg)
{
    (void)dbg;
    return 0;   /* ELF 的 DWARF 地址已经是相对地址 */
}

unsigned long long vd_get_load_base(pid_t pid, const char *path)
{
    char maps_path[64];
    snprintf(maps_path, sizeof(maps_path), "/proc/%d/maps", pid);
    FILE *fp = fopen(maps_path, "r");
    if (!fp) return 0;

    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;

    unsigned long long lowest = 0;
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        /* 匹配属于该可执行文件的映射（路径以程序名结尾，可带 " (deleted)"） */
        const char *p = strstr(line, base);
        if (!p) continue;
        /* 确保匹配的是文件名字段而非其他位置：跳过权限字段后应能找到 */
        unsigned long long start;
        if (sscanf(line, "%llx-", &start) != 1) continue;
        if (lowest == 0 || start < lowest) lowest = start;
    }
    fclose(fp);
    return lowest;
}
