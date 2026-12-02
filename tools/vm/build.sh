#!/bin/sh
# build.sh - 构建 QEMU 裸机验证镜像（vdtest.elf）与要喂给它的 veridoc.dll
#
# 分成两个链接阶段，原因值得记一笔：
#   1. QEMU 的 Multiboot 装载器只认 ELF32，所以 32 位部分用 as --32 / gcc -m32。
#   2. 64 位部分不能直接塞进 -m elf_i386 的链接：objcopy 把 x86-64 目标文件
#      转成 ELF32 容器时会把 .rela.text 里的 R_X86_64_32S / PLT32 重定位
#      整段丢掉，结果是进了长模式但所有字符串字面量指向 0 附近 —— 打印出来
#      只剩 "0x"，文字全部消失，极难排查。
#      所以先用 ld -m elf_x86_64 在 0x200000 处把 64 位部分链成最终地址，
#      再用 objcopy -O binary 取原始字节，内嵌进 32 位加载器，
#      由 enter_long_mode() 搬到 0x200000 后跳过去。
set -e
cd "$(dirname "$0")"

CC32="gcc -m32 -ffreestanding -nostdlib -std=c99 -fno-pic -fno-stack-protector -O1"
CC64="gcc -m64 -ffreestanding -nostdlib -std=c99 -fno-pic -fno-stack-protector -mcmodel=kernel -O1"
WARN="-Wall -Wextra -Wno-unused-parameter -Wno-unused-function"

echo "[0/5] 构建 veridoc.dll（真实 PE 代码，交给裸机加载器解析执行）"
# 只编 core 需要的部分：后端换成 Windows 的 PE 解析，但不链 Capstone
# 与 libdwarf —— 裸机里没有这些库，符号表与 PE 头解析才是要验证的东西。
for f in api var_eval util source inject_common \
         platform/breakpoint_common platform/thread_common \
         platform/windows/backend platform/windows/pe_info \
         platform/windows/inject; do
    x86_64-w64-mingw32-gcc -c -O2 -DVD_NO_CAPSTONE \
        -I../../include -I../../src -I../../src/platform \
        "../../src/$f.c" -o "dll_$(basename "$f").o"
done
x86_64-w64-mingw32-gcc -c dllmain.c -o dll_dllmain.o
# 三条都必须：
#   -Wl,export.def           .def 必须经 -Wl 传给链接器，否则生成的 DLL 没有导出表
#   --image-base,0x400000    MinGW 默认 ImageBase 是 0x3b9xxxxxx（超过 32 位），
#                            裸机加载器只有 32 位地址，u32 一截就变成 0x730000，
#                            节却按 RVA 展开到别的地址，导出表读出来全是 0
#   --disable-reloc-section  裸机不做重定位，去掉 .reloc 省得误导
x86_64-w64-mingw32-gcc -shared -o veridoc.dll \
    dll_*.o -Wl,export.def \
    -Wl,--image-base,0x400000 -Wl,--disable-reloc-section \
    -lkernel32
rm -f dll_*.o
echo "      $(ls -l veridoc.dll | awk '{print $5}') 字节"

echo "[1/5] 生成 64 位 blob"
$CC64 $WARN -c k64.c -o k64.o
as --64 entry64.S -o entry64.o
ld -m elf_x86_64 -T link64.ld -o k64_final.elf k64.o entry64.o
objcopy -O binary k64_final.elf k64_final.bin
python3 - <<'PY'
d = open('k64_final.bin','rb').read()
out = ['/* k64_blob.h - 自动生成，勿手改（由 build.sh 从 k64_final.bin 生成） */',
       '#ifndef K64_BLOB_H', '#define K64_BLOB_H', '',
       '#define K64_BLOB_ADDR 0x00200000u',
       'static const unsigned char k64_blob[] = {']
for i in range(0, len(d), 12):
    out.append('    ' + ','.join('0x%02x' % b for b in d[i:i+12]) + ',')
out += ['};', '#define K64_BLOB_SIZE %du' % len(d), '', '#endif']
open('k64_blob.h','w').write('\n'.join(out) + '\n')
print('      blob %d 字节' % len(d))
PY

echo "[2/5] 构建 32 位加载器"
as --32 entry32.S -o entry32.o
$CC32 $WARN -c fwcfg.c  -o fwcfg.o
$CC32 $WARN -c loader.c -o loader.o
$CC32 $WARN -c longmode.c -o longmode.o
as --32 gdt64.S -o gdt64.o

echo "[3/5] 链接最终镜像"
ld -m elf_i386 -T link.ld -o vdtest.elf \
    entry32.o loader.o fwcfg.o longmode.o gdt64.o

echo "[4/5] 检查 .bss 是否越界（必须远小于 8MB 恒等映射）"
readelf -S vdtest.elf | grep -E '\.bss|\.stack'

echo "[5/5] 完成：$(pwd)/vdtest.elf"
echo
echo "运行："
echo "  ./run.sh"
