#!/usr/bin/env bash
# Windows 构建脚本（两种模式）
set -e
cd "$(dirname "$0")/.."

if [ "$1" = "--cross" ]; then
    # 在 Linux 上交叉编译 Windows 版本（需 mingw-w64）
    echo "== 交叉编译 Windows x86-64 =="
    cmake -S . -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
    cmake --build build-win -j4
    echo "产物: build-win/veridoc.exe"
else
    echo "在 Windows 上请用以下任一方式："
    echo "  1) MinGW:  cmake -S . -B build && cmake --build build"
    echo "  2) MSVC:   在 'x64 Native Tools Command Prompt' 中执行"
    echo "             cmake -S . -B build && cmake --build build --config Release"
    echo "  3) Linux 交叉编译: bash scripts/build-windows.sh --cross"
fi
