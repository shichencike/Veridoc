#!/bin/sh
# run.sh - 在 QEMU 裸机里跑 veridoc（不需要 Windows 镜像）
set -e
cd "$(dirname "$0")"
[ -f vdtest.elf ]  || ./build.sh
# veridoc.dll 也在 build.sh 里产出（把真实构建编成 PE 供裸机加载）；
# 单独检查一次，缺了就说明 build.sh 没跑成功，避免直接喂一个空文件给 QEMU。
[ -f veridoc.dll ] || ./build.sh
exec qemu-system-x86_64 \
    -kernel vdtest.elf \
    -m 1024 \
    -display none \
    -serial stdio \
    -no-reboot \
    -fw_cfg name=opt/veridoc.dll,file=veridoc.dll
