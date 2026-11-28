#!/usr/bin/env bash
# Termux (Android) 构建脚本
# 在 Termux 内执行：pkg install -y clang cmake make libelf libcapstone
set -e

cd "$(dirname "$0")/.."

echo "== Veridoc Termux 构建 =="

# 检查必需工具
for t in clang cmake; do
    command -v "$t" >/dev/null 2>&1 || { echo "缺少 $t，请先 pkg install clang cmake"; exit 1; }
done

# Termux 上 libdwarf 未必可用；默认关闭 DWARF，用 ELF 符号级调试
# 若已安装 libdwarf，可去掉 -DVD_WITH_DWARF=OFF
CC=clang cmake -S . -B build-termux \
    -DCMAKE_BUILD_TYPE=Release \
    -DVD_WITH_DWARF=OFF
cmake --build build-termux -j4

echo ""
echo "构建完成: build-termux/veridoc"
echo "用法: ./build-termux/veridoc <可执行文件>"
echo ""
echo "注意：Android 的 ptrace 在某些设备上受 seccomp/SELinux 限制，"
echo "      若 run 失败，请确认 Termux 已获得所需权限或使用可调试的二进制。"
