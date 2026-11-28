/* util.c - 通用工具函数（跨平台） */
#include "internal.h"

#include <limits.h>

#ifdef VD_WINDOWS
#  include <direct.h>
#else
#  include <unistd.h>
#  include <dlfcn.h>
#endif

void *vd_xmalloc(size_t n)
{
    void *p = malloc(n);
    if (!p) { fprintf(stderr, "veridoc: 内存不足\n"); abort(); }
    return p;
}

void *vd_xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n);
    if (!q) { fprintf(stderr, "veridoc: 内存不足\n"); abort(); }
    return q;
}

char *vd_xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = vd_xmalloc(n);
    memcpy(p, s, n);
    return p;
}

/*
 * Itanium ABI C++ 符号反修饰（fibonacci(int) <- _Z9fibonaccii）。
 * 通过 dlopen 动态加载，避免给纯 C 项目引入静态 C++ 运行时依赖；
 * 找不到 C++ ABI 库时返回 NULL，调用方降级显示原始符号。
 */
char *vd_demangle(const char *name)
{
#ifndef VD_WINDOWS
    if (!name || name[0] != '_' || name[1] != 'Z') return NULL;

    typedef char *(*demangle_fn)(const char *, char *, size_t *, int *);
    static demangle_fn fn = NULL;
    static int tried = 0;
    if (!tried) {
        tried = 1;
        void *h = dlopen("libstdc++.so.6", RTLD_LAZY);
        if (!h) h = dlopen("libc++abi.so.1", RTLD_LAZY);
        if (h) fn = (demangle_fn)dlsym(h, "__cxa_demangle");
    }
    if (!fn) return NULL;

    int status = 0;
    char *out = fn(name, NULL, NULL, &status);
    return status == 0 ? out : NULL;
#else
    (void)name;
    return NULL;
#endif
}

char *vd_path_absolute(const char *path)
{
#ifdef VD_WINDOWS
    char buf[_MAX_PATH];
    if (_fullpath(buf, path, sizeof(buf))) return vd_xstrdup(buf);
#else
    char buf[PATH_MAX];
    if (realpath(path, buf)) return vd_xstrdup(buf);
    if (path[0] != '/' && getcwd(buf, sizeof(buf))) {
        size_t n = strlen(buf) + strlen(path) + 2;
        char *p = vd_xmalloc(n);
        snprintf(p, n, "%s/%s", buf, path);
        return p;
    }
#endif
    return vd_xstrdup(path);
}
