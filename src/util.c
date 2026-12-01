/* util.c - 通用工具函数（跨平台） */
#include "internal.h"

#include <limits.h>

#ifdef VD_WINDOWS
#  include <direct.h>
#else
#  include <unistd.h>
#  include <dlfcn.h>
#  include <time.h>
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
        if (h) {
            void *sym = dlsym(h, "__cxa_demangle");
            /* ISO C 不允许 void* 直接转函数指针（-Wpedantic 会报）。
               用 memcpy 搬运；两者宽度不同的平台直接放弃反修饰。 */
            if (sym && sizeof(fn) == sizeof(sym)) memcpy(&fn, &sym, sizeof(fn));
        }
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

/* 单调微秒：trace 的相对时间基准。
   用微秒而不是毫秒——连续的 step 往往在 1ms 内走完，毫秒精度会显示成
   一串相同的时间戳，看起来像"没记录时间"。
   Windows 用 GetTickCount64（毫秒）乘以 1000，POSIX 用 CLOCK_MONOTONIC。
   刻意不用 timespec_get/TIME_UTC——MinGW 的头文件不提供这个 C11 宏。 */
unsigned long long vd_now_us(void)
{
#ifdef VD_WINDOWS
    return (unsigned long long)GetTickCount64() * 1000ULL;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (unsigned long long)ts.tv_sec * 1000000ULL +
           (unsigned long long)(ts.tv_nsec / 1000);
#endif
}
