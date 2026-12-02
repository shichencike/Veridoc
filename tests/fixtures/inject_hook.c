/*
 * inject_hook.c - 被注入的共享库
 *
 * 构造器里什么都不做（写文件会污染测试环境），
 * 只要能成功 dlopen 就足以证明注入链路是通的。
 */
int hook_answer(void) { return 42; }

__attribute__((constructor)) static void on_load(void)
{
    /* 故意留空：注入成功与否由调用方读返回值判断 */
}
