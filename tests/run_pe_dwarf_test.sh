#!/usr/bin/env bash
# 在 Linux 上用 MinGW 编译带 DWARF 的 PE，再用 harness 验证
# PE 内嵌 DWARF 变量解码与 VA -> RVA 归一化。
set -euo pipefail

cd "$(dirname "$0")/.."

CROSS_CC=${CROSS_CC:-x86_64-w64-mingw32-gcc}
command -v "$CROSS_CC" >/dev/null 2>&1 || {
    echo "缺少 $CROSS_CC，请先安装 mingw-w64" >&2
    exit 1
}

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

echo "编译 MinGW PE 示例..."
"$CROSS_CC" -g -O0 -o "$TMP/demo-pe.exe" examples/demo.c

echo "编译 PE DWARF harness..."
gcc -std=c11 -D_GNU_SOURCE -Wall -Wextra -Iinclude -Isrc \
    -o "$TMP/pe_dwarf_harness" tests/pe_dwarf_harness.c \
    src/platform/posix/dwarf_vars.c src/util.c \
    -ldwarf -lelf -lz

echo "验证 PE 内嵌 DWARF 变量解码..."
"$TMP/pe_dwarf_harness" "$TMP/demo-pe.exe"

echo "PE DWARF harness 通过"
