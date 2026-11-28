#!/usr/bin/env bash
# Veridoc 端到端测试：用脚本喂入命令并断言输出。
set -u

cd "$(dirname "$0")/.."
PASS=0
FAIL=0

check() {
    local name="$1" output="$2" pattern="$3"
    # 去掉 ANSI 颜色码后再匹配，避免颜色转义序列干扰
    local clean
    clean=$(echo "$output" | sed 's/\x1b\[[0-9;]*m//g')
    if echo "$clean" | grep -q "$pattern"; then
        echo "  ✓ $name"
        PASS=$((PASS+1))
    else
        echo "  ✗ $name (未找到: $pattern)"
        FAIL=$((FAIL+1))
    fi
}

echo "编译（CMake）..."
cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Release >/dev/null || exit 1
cmake --build build-cmake -j4 >/dev/null || exit 1
cp build-cmake/veridoc ./veridoc
gcc -g -O0 -o examples/demo examples/demo.c || exit 1

echo ""
echo "[测试 1] 断点命中与源码定位"
OUT=$(printf 'break factorial\nrun\ncontinue\nwhere\nquit\n' | timeout 15 ./veridoc examples/demo 2>&1)
check "断点设置" "$OUT" "断点已设置"
check "程序启动" "$OUT" "程序已启动"
check "停在 factorial" "$OUT" "函数: factorial"
check "源码行号" "$OUT" "demo.c:4"

echo ""
echo "[测试 2] 调用栈与寄存器"
OUT=$(printf 'break factorial\nrun\ncontinue\nbacktrace\nregs\nquit\n' | timeout 15 ./veridoc examples/demo 2>&1)
check "调用栈帧" "$OUT" "调用栈 (2 帧)"
check "栈顶函数" "$OUT" "#0  factorial"
check "寄存器 rax" "$OUT" "rax.*0x5"

echo ""
echo "[测试 3] 反汇编"
OUT=$(printf 'break factorial\nrun\ncontinue\ndisasm 8\nquit\n' | timeout 15 ./veridoc examples/demo 2>&1)
check "反汇编地址" "$OUT" "反汇编 @"
check "endbr64 指令" "$OUT" "endbr64"
check "push rbp 指令" "$OUT" "push.*rbp"

echo ""
echo "[测试 4] 单步与 print"
OUT=$(printf 'break factorial\nrun\ncontinue\nstep\nprint rax\nprint factorial\nquit\n' | timeout 15 ./veridoc examples/demo 2>&1)
check "单步完成" "$OUT" "单步完成"
check "print 寄存器" "$OUT" "rax = 0x5"
check "print 符号" "$OUT" "factorial ="

echo ""
echo "[测试 5] 断点信息与文档"
OUT=$(printf 'break factorial\nrun\ninfo break\nhelp break\nquit\n' | timeout 15 ./veridoc examples/demo 2>&1)
check "断点列表" "$OUT" "编号.*地址.*位置"
check "帮助文档" "$OUT" "用法: break"

echo ""
echo "[测试 6] DWARF 局部变量求值"
OUT=$(printf 'break factorial\nrun\ncontinue\nnext\nnext\nnext\nnext\nnext\nprint n\nprint result\nquit\n' | timeout 20 ./veridoc examples/demo 2>&1)
check "print 参数 n" "$OUT" "n = 5"
check "print 局部变量 result" "$OUT" "result = 1"

echo ""
echo "[测试 7] 多帧变量选择（frame / up / down）"
OUT=$(printf 'break factorial\nrun\ncontinue\nnext\nnext\nnext\nnext\nnext\nup\nprint n\nprint base\ndown\nprint result\nframe 1\nprint base\nquit\n' | timeout 20 ./veridoc examples/demo 2>&1)
check "up 切换到调用者帧" "$OUT" "当前帧: #1"
check "上层帧参数 n" "$OUT" "n = 5"
check "上层帧局部变量 base" "$OUT" "base = 6"
check "down 回到栈顶帧" "$OUT" "当前帧: #0"
check "栈顶局部变量 result" "$OUT" "result = 1"
check "frame 指定帧" "$OUT" "当前帧: #1"

echo ""
echo "================================"
echo "通过: $PASS, 失败: $FAIL"
echo "================================"
[ "$FAIL" -eq 0 ]
