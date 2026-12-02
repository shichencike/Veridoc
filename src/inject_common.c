/*
 * inject.c - DLL 注入
 *
 * 思路（和业界那套"经典注入"一致，只是这里自己写一遍）：
 *
 *   1. 目标进程停在断点上，不能直接 CreateRemoteThread 乱搞——
 *      那样会和调试事件流打架，还会让目标短暂跑起来破坏"停着"的语义。
 *   2. 所以借当前线程的手：往目标进程写一小段桩代码 + 一个参数块，
 *      把 rip 指到桩上，rsp 指到参数块，然后"继续"（其实是 CONT/单步）。
 *   3. 桩做的事只有两件：把参数块里的路径指针取出来传给 LoadLibraryW，
 *      返回后往固定地址写一个"做完了"的标记，然后执行 int3 停回调试器。
 *   4. 调试器看到 int3，读回 rax = HMODULE，恢复原现场。
 *
 * 关键点：桩代码只用寄存器相对寻址和立即数，不依赖任何外部符号，
 * 因为它是在目标进程里凭空执行的，没有链接器帮它重定位。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"
#include "veridoc.h"

/* 桩代码的布局（x86-64，Intel 语法的机器码）
 *
 *   mov rax, <LoadLibraryW>      ; 48 B8 imm64
 *   mov rcx, <参数块地址>         ; 48 B9 imm64
 *   sub rsp, 0x28                ; Win64 影子空间 + 对齐（call 前 rsp%16==8）
 *   call rax                     ; FF D0
 *   add rsp, 0x28                ; 48 83 C4 28
 *   mov rdx, <结果槽地址>         ; 48 BA imm64
 *   mov [rdx], rax               ; 48 89 02
 *   int3                         ; CC
 *
 * 注意 Win64 调用约定：rcx/rdx/r8/r9 传参，栈上留 32 字节影子空间。
 * 参数块的第一项就是 wide 字符串本身（不需要再解引用一层）。
 */
#define STUB_SIZE 256
#define BACK_OFF  0xC0   /* [B] 段在桩内的偏移 */

/* 参数块布局（1MB）。
 *
 * 两个约束同时要满足：
 *
 * ① **栈必须往块内生长，且要够大。** Linux 的内核在 mmap(NULL, ...) 时把
 *    匿名映射放在"已映射区最低地址再往下"，也就是目标 libc 基址的下方。
 *    所以块的上方紧挨着 libc 映像，绝不能让栈涨出块顶——涨出去就是撞进
 *    别的映像，SIGSEGV 崩在库里，看起来像"桩写错了"。
 *    glibc 的 dlopen 一路会用到几 KB 到几十 KB 的栈（_dl_map_object 里
 *    realpath / 路径处理），给 4KB 必定压穿，给 1MB 绰绰有余。
 *
 * ② **桩不能被栈压掉。** 于是把栈顶放在块的高位、向下生长，
 *    桩/路径/结果槽全部压在最低的 8KB 里，栈要从 1MB 高处一路压到 8KB
 *    才会碰到它们——那已经是栈溢出级别的深度了。
 *
 *   0x000000  桩代码（256 字节）
 *   0x000100  路径字符串
 *   0x000500  结果槽
 *   0x0FF000  栈顶（向下生长，可用约 1MB - 8KB）
 */
#define ARG_BLOCK_SIZE  0x100000
#define STUB_OFFSET     0x000000
#define PATH_OFFSET     0x000100
#define RESULT_STUB_OFF 0x000500
#define STACK_TOP_OFF   0x0FF000


/* ------------------------------------------------------------------ */
/* 后端原语（各平台实现）                                              */
/* ------------------------------------------------------------------ */

/* vd_inject_alloc / vd_inject_free 的声明在 internal.h 里，
 * 各平台后端（backend.c 等）也要用，不能在这里重复声明。 */

/* 解析目标进程里 LoadLibraryW 的地址（Windows: kernel32 导出；
 * POSIX: dlopen）。返回 0 表示不支持。 */
unsigned long long vd_inject_loadlib_addr(vd_debugger_t *dbg);

/* 把 UTF-8 路径转成目标进程能用的 wide 字符串，写入 buf（元素数为 wchar 个数）。
 * 返回写出的宽字符数（含结尾 0），失败返回 0。 */
size_t vd_inject_path_to_wide(const char *path, void *buf, size_t buf_bytes);

/* 让目标跑起来直到桩里的 int3 命中（各平台实现）。 */
vd_status_t vd_inject_continue(vd_debugger_t *dbg, unsigned long long *out_rax);

/* ------------------------------------------------------------------ */
/* 主流程                                                              */
/* ------------------------------------------------------------------ */

/* 往缓冲里放一条 "mov r64, imm64"，返回新位置。
 * 指令编码：REX.W + B8+rd，后跟 8 字节立即数。 */
unsigned char *vd_emit_mov_imm64(unsigned char *w, unsigned char reg,
                                 unsigned long long v)
{
    *w++ = (unsigned char)(0x48 | ((reg >= 8) ? 0x01 : 0x00));  /* REX.W (+B) */
    *w++ = (unsigned char)(0xB8 + (reg & 7));
    memcpy(w, &v, 8);
    return w + 8;
}

vd_status_t vd_inject_dll(vd_debugger_t *dbg, const char *dll_path,
                          unsigned long long *out_base)
{
    if (!dbg || !dll_path || !*dll_path) return VD_ERR_INVAL;
    if (!dbg->running) return VD_ERR_STATE;

    /* 目标进程里 LoadLibraryW / dlopen 的地址 */
    unsigned long long loadlib = vd_inject_loadlib_addr(dbg);
    if (!loadlib) return VD_ERR_NOTSUP;

    /* 目标进程里的一块可执行内存（Win: VirtualAllocEx，POSIX: 远程 mmap）。
       1MB 是有意的：栈要够大到容得下 dlopen 的全部栈帧，见下面的布局说明。 */
    unsigned long long mem = vd_inject_alloc(dbg, ARG_BLOCK_SIZE);
    if (!mem) return VD_ERR_NOMEM;

    unsigned char *block = (unsigned char *)calloc(1, ARG_BLOCK_SIZE);
    if (!block) {
        vd_inject_free(dbg, mem, ARG_BLOCK_SIZE);
        return VD_ERR_NOMEM;
    }

    vd_status_t ret = VD_OK;
    unsigned long long result = 0;
    vd_regs_t saved;
    int have_saved = 0;

    /* ---- 1. 路径字符串（Windows: UTF-16，POSIX: UTF-8） ---- */
    size_t path_bytes = (size_t)(strlen(dll_path) + 2) * sizeof(wchar_t);
    if (PATH_OFFSET + path_bytes > RESULT_STUB_OFF) {
        ret = VD_ERR_INVAL;
        goto done;
    }
    if (!vd_inject_path_to_wide(dll_path, block + PATH_OFFSET, path_bytes)) {
        ret = VD_ERR_INVAL;
        goto done;
    }

    /* ---- 2. 生成桩代码 ----
     *
     * 桩分两段：
     *
     *   [A] 准备参数，call 装载函数
     *   [B] 装载函数 ret 回来之后：把 rax 写进结果槽，int3 停回调试器
     *
     * [A] 必须用 call，不能"push 一个假 caller 再 jmp"。
     * 曾经为了讨好 glibc 的 _dl_find_dso_for_object（它会拿返回地址去查
     * 所属模块）而伪造 caller，结果反而更糟：dlopen 内部拿到一个
     * 指向别处的返回地址，后续流程跳到映像之外的坏地址上，
     * SIGSEGV 的 rip 落点还非常稳定，看起来像"桩写错了"。
     * 老老实实用 call，[rsp] 上就是我们自己的 [B] 段地址，
     * 栈布局与任何一次正常函数调用毫无区别，dlopen 根本不会挑刺。
     */
    unsigned char stub[STUB_SIZE];
    memset(stub, 0x90, sizeof(stub));       /* nop 填充，反汇编时更好看 */
    unsigned char *w = stub;

#ifdef _WIN32
    /* Win64：rcx 传第一个参数，栈上要留 32 字节影子空间 */
    w = vd_emit_mov_imm64(w, 1, mem + PATH_OFFSET);        /* mov rcx, path */
    w = vd_emit_mov_imm64(w, 0, loadlib);                  /* mov rax, LoadLibraryW */
    *w++ = 0x48; *w++ = 0x83; *w++ = 0xEC; *w++ = 0x28; /* sub rsp, 0x28 */
    *w++ = 0xFF; *w++ = 0xD0;                           /* call rax */
    *w++ = 0x48; *w++ = 0x83; *w++ = 0xC4; *w++ = 0x28; /* add rsp, 0x28 */
#else
    /* SysV：rdi = path，rsi = flags。dlopen 是两个参数，
       少给 rsi 会让它拿着垃圾 flags 进 libc 里炸掉。RTLD_LAZY = 1。 */
    w = vd_emit_mov_imm64(w, 7, mem + PATH_OFFSET);        /* mov rdi, path */
    w = vd_emit_mov_imm64(w, 6, 1);                        /* mov rsi, RTLD_LAZY */
    /* 用 call 而不是"伪造 caller + jmp"：call 压进栈的就是 [B] 段地址，
       dlopen ret 回来直接落到 [B]，栈布局与正常调用完全一致，
       不会出现"它拿返回地址去查模块却查不到"的麻烦。 */
    w = vd_emit_mov_imm64(w, 0, loadlib);                  /* mov rax, dlopen */
    *w++ = 0xFF; *w++ = 0xD0;                           /* call rax        */
#endif

    /* [B] 必须落在 BACK_OFF 处——装载函数 ret 到这个地址 */
    while ((size_t)(w - stub) < BACK_OFF) *w++ = 0x90;
    w = vd_emit_mov_imm64(w, 2, mem + RESULT_STUB_OFF);    /* mov rdx, 结果槽 */
    *w++ = 0x48; *w++ = 0x89; *w++ = 0x02;              /* mov [rdx], rax */
    *w++ = 0xCC;                                        /* int3           */

    memcpy(block + STUB_OFFSET, stub, sizeof(stub));

    /* ---- 3. 写进目标进程 ---- */
    if (vd_write_mem(dbg, mem, block, ARG_BLOCK_SIZE) != VD_OK) {
        ret = VD_ERR_SYSCALL;
        goto done;
    }

    /* ---- 4. 改 rip/rsp，让目标从桩开始跑 ---- */
    if (vd_get_regs(dbg, &saved) != VD_OK) {
        ret = VD_ERR_SYSCALL;
        goto done;
    }
    have_saved = 1;

    vd_regs_t regs = saved;
    regs.rip = mem + STUB_OFFSET;

    /* 栈顶取块内 STACK_TOP_OFF，向下生长。
     *
     * 这里的取值是踩过坑才定下来的，解释一下为什么是"块内高位"：
     *  - 不能用目标原来的栈：dlopen 要压几十 KB，而原栈下方未必还是可用页；
     *  - 不能把栈放在块的下方：块是 mmap(NULL) 出来的，紧贴 libc，
     *    往下长会撞进别的映射；
     *  - 所以栈顶放在块内 0xFF000（块顶下方 4KB），往低处长，
     *    可用近 1MB；桩/路径/结果槽都在最低的 8KB 里，
     *    栈要一路压到 8KB 才会碰到它们，深度已经是"栈溢出"级别。
     *
     * 早先版本只给 4KB 栈，dlopen 直接压穿到块外，表现为 SIGSEGV
     * 落在 libc 映像之外的地址——看起来完全不像"栈不够"。 */
    regs.rsp = (mem + STACK_TOP_OFF) & ~0xFULL;

    if (vd_set_regs(dbg, &regs) != VD_OK) {
        ret = VD_ERR_SYSCALL;
        goto done;
    }

    if (getenv("VD_INJECT_TRACE"))
        fprintf(stderr,
                "[inject] mem=0x%llx stub=0x%llx path=0x%llx rsp=0x%llx loadlib=0x%llx fs=0x%llx\n",
                mem, mem + STUB_OFFSET, mem + PATH_OFFSET, regs.rsp, loadlib, regs.fs_base);

    /* ---- 5. 放行，等桩尾的 int3 ----
     *
     * 必须用 vd_inject_continue，不能用 vd_continue：后者会先检查
     * "rip 处有没有断点"并单步越过——我们的 rip 刚被指到桩上，
     * 这一步就会把刚才的改动抹掉，桩根本不会执行。 */
    {
        unsigned long long rax = 0;
        ret = vd_inject_continue(dbg, &rax);

        int sig = (int)dbg->stop_signal;
        if (getenv("VD_INJECT_TRACE"))
            fprintf(stderr,
                    "[inject] rc=%d sig=%d rax=0x%llx stop=0x%llx\n",
                    (int)ret, sig, rax, dbg->stop_addr);

        /* 只有真正撞到 int3（SIGTRAP）才算桩跑完了。
           wait_focus 遇到 SIGSEGV 也会"正常返回"，所以不能只看 rc。 */
        if (ret == VD_OK && sig == 5 /* SIGTRAP */) {
            vd_read_mem(dbg, mem + RESULT_STUB_OFF, &result, sizeof(result));
            /* 结果槽没写进去时退回 rax（桩被中途打断的情形） */
            if (!result && rax) result = rax;
        } else if (sig) {
            /* 崩溃现场快照：定位"进了库才崩"这类问题时，只看 rip 不够，
               还得知道 rsp 落在哪、栈顶几个值是什么。仅在 TRACE 下打印。 */
            if (getenv("VD_INJECT_TRACE")) {
                vd_regs_t cr;
                if (vd_get_regs(dbg, &cr) == VD_OK) {
                    unsigned long long top[4] = {0, 0, 0, 0};
                    vd_read_mem(dbg, cr.rsp, top, sizeof(top));
                    fprintf(stderr,
                            "[inject] 崩溃现场 rip=0x%llx rsp=0x%llx rbp=0x%llx "
                            "rdi=0x%llx rsi=0x%llx\n"
                            "         栈顶 [rsp]=0x%llx +8=0x%llx +16=0x%llx\n",
                            cr.rip, cr.rsp, cr.rbp, cr.rdi, cr.rsi,
                            top[0], top[1], top[2]);
                }
            }
            /* 桩或装载函数崩了：如实返回错误，别让调用方以为注入成功 */
            ret = VD_ERR_SYSCALL;
        }
    }

done:
    /* 无论成败都恢复现场：注入不能把目标搞得半死不活 */
    if (have_saved) {
        vd_set_regs(dbg, &saved);
        dbg->stop_signal = 0;
        dbg->stop_addr = saved.rip;
    }
    vd_inject_free(dbg, mem, ARG_BLOCK_SIZE);
    free(block);

    if (ret != VD_OK) return ret;
    if (out_base) *out_base = result;
    return VD_OK;
}
