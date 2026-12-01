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

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

    /* 用完整路径匹配。只比文件名会误中：PIE 程序启动时 ld.so / libc 的映射
       行里同样会出现同名（甚至同路径）条目，取最低地址就会得到 0x7f... 这种
       栈区基址，断点和源码定位全部错位。 */
    char real[PATH_MAX];
    const char *want = path;
    if (realpath(path, real)) want = real;

    unsigned long long lowest = 0;
    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        char *arrow = strchr(line, '/');
        if (!arrow) continue;
        char *end = strstr(arrow, " (deleted)");
        if (end) *end = '\0';
        else {
            size_t n = strlen(arrow);
            if (n && arrow[n - 1] == '\n') arrow[n - 1] = '\0';
        }
        if (strcmp(arrow, want) != 0 && strcmp(arrow, path) != 0) continue;
        unsigned long long start;
        if (sscanf(line, "%llx-", &start) != 1) continue;
        if (lowest == 0 || start < lowest) lowest = start;
    }
    fclose(fp);
    return lowest;
}

/* 读 /proc/<pid>/exe 的符号链接。attach 时先拿到映像路径，才能装载符号表，
   否则附加之后只能看到一串裸地址。 */
vd_status_t vd_process_image(pid_t pid, char *out, size_t out_len)
{
    if (!out || out_len < 2) return VD_ERR_INVAL;
    char p[64];
    snprintf(p, sizeof(p), "/proc/%d/exe", (int)pid);
    ssize_t n = readlink(p, out, out_len - 1);
    if (n <= 0) { out[0] = '\0'; return VD_ERR_NOTFOUND; }
    out[n] = '\0';
    return VD_OK;
}
