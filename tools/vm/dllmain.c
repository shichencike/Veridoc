/* dllmain.c - 裸机 DLL 的入口点（没有 CRT，自己给一个 DllMain）
 *
 * QEMU 裸机加载器直接把 DLL 的节展开到 ImageBase，不跑 Windows 加载器，
 * 所以这个 DllMain 实际上不会被调用；它存在的意义只是让链接器有一个
 * 合法的入口符号，并且证明这份 DLL 在真实 Windows 上也能被 LoadLibrary。
 */
#include <windows.h>

int __stdcall DllMain(HINSTANCE h, DWORD reason, LPVOID p)
{
    (void)h; (void)reason; (void)p;
    return 1;
}
