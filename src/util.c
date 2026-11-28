/* util.c - 通用工具函数 */
#include "internal.h"

#include <errno.h>
#include <limits.h>
#include <unistd.h>

void *vd_xmalloc(size_t n)
{
    void *p = malloc(n);
    if (!p) {
        fprintf(stderr, "veridoc: 内存不足\n");
        abort();
    }
    return p;
}

void *vd_xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n);
    if (!q) {
        fprintf(stderr, "veridoc: 内存不足\n");
        abort();
    }
    return q;
}

char *vd_xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = vd_xmalloc(n);
    memcpy(p, s, n);
    return p;
}

char *vd_path_absolute(const char *path)
{
    char buf[PATH_MAX];
    if (realpath(path, buf)) return vd_xstrdup(buf);

    /* 相对路径且文件不存在时，拼接当前目录 */
    if (path[0] != '/' && getcwd(buf, sizeof(buf))) {
        size_t n = strlen(buf) + strlen(path) + 2;
        char *p = vd_xmalloc(n);
        snprintf(p, n, "%s/%s", buf, path);
        return p;
    }
    return vd_xstrdup(path);
}
