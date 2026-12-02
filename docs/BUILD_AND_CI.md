# Veridoc 构建、CI 与发布指南

> 版本 0.2.2 · 最终归档版<br>
> 本文只讲“怎么把它编出来、测出来、发出去”。设计原理见 [ARCHITECTURE.md](ARCHITECTURE.md)。

---

## 1. 依赖矩阵

| 依赖 | Linux 完整版 | Linux 精简版 | Termux | Windows 交叉 | Windows 原生 |
|---|---|---|---|---|---|
| CMake ≥ 3.16 | 必需 | 必需 | 必需 | 必需 | 必需 |
| gcc / clang | 必需 | 必需 | clang | x86_64-w64-mingw32-gcc | MinGW-w64 gcc |
| libelf | 必需 | 必需 | `libelf` | — | — |
| libdwarf | 推荐（CI 固定 20210528） | 不需要 | 可选 | — | MSYS2 MINGW64 无此包，CI 不启用 |
| Capstone | 推荐 | 推荐 | `libcapstone` | 可选 | `mingw-w64-x86_64-capstone` |
| readline | 可选 | 可选 | 可选 | — | — |
| mingw-w64 | — | — | — | 必需 | — |
| QEMU + `as`/`ld` 多目标 | 仅裸机验证 | — | — | 仅裸机验证 | — |

缺少 libdwarf 会自动降级：断点、反汇编、符号、全局变量（符号表）仍可用，只是没有源码行号与局部变量。缺少 Capstone 会定义 `VD_NO_CAPSTONE`，反汇编受限。缺少 readline 会定义 `VD_NO_READLINE`，改用 `fgets`。

> **API 兼容性**：本项目使用 libdwarf 的传统接口（`dwarf_init`、`Dwarf_Locdesc`、`dwarf_siblingof` 等）。2023 年之后的 libdwarf 移除了这些接口，因此 CI 通过 `.github/actions/setup-libdwarf` 从源码固定构建 **20210528**。本地构建也应使用该版本或兼容版本。

---

## 2. CMake 选项

| 选项 | 默认 | 作用 |
|---|---|---|
| `VD_WITH_DWARF` | `ON` | POSIX 端启用 libdwarf；找不到时自动降级并编译 `dwarf_stub.c` |
| `VD_WINDOWS_DWARF` | `OFF` | Windows 端启用 PE 内嵌 DWARF 行号/变量；需 MinGW libdwarf |
| `VD_STATIC` | `OFF` | 非 Windows 下尽量静态链接 |

构建目标只有一个可执行文件 `veridoc`。公共源文件始终包含 `api.c`、`var_eval.c`、`docs.c`、`main.c`、`inject_common.c` 等；平台源文件按 `WIN32` 分支选择。

> 交叉编译坑：POSIX 才链接 `m dl`。Windows 分支跳过，否则 MinGW 下 `-ldl` 会直接链接失败。

---

## 3. Linux / Termux 构建

### 3.1 Linux 完整版

```bash
sudo apt-get install -y cmake gcc g++ \
  libelf-dev libdwarf-dev libcapstone-dev libreadline-dev

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
./build/veridoc examples/demo
```

### 3.2 Linux 精简版（无 DWARF）

```bash
cmake -S . -B build-min -DCMAKE_BUILD_TYPE=Release -DVD_WITH_DWARF=OFF
cmake --build build-min -j4
```

### 3.3 Termux (Android)

```bash
pkg install -y clang cmake make libelf libcapstone
bash scripts/build-termux.sh
./build-termux/veridoc examples/demo
```

脚本默认关 DWARF 以适配 Termux 依赖情况。部分设备的 seccomp/SELinux 会限制 ptrace，需要设备允许调试。

---

## 4. Windows 构建

### 4.1 在 Linux 上交叉编译

```bash
sudo apt-get install -y cmake mingw-w64
bash scripts/build-windows.sh --cross
# 产物：build-win/veridoc.exe
```

交叉产物使用 Win32 Debug API 后端，可在 CI 里验证可构建性并作为 artifact 下载。

### 4.2 Windows 原生（MSYS2 / MinGW-w64）

```bat
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
```

需要 PE 内嵌 DWARF 的行号与局部变量时：

```bash
pacman -S mingw-w64-x86_64-libdwarf
cmake -S . -B build -G "MinGW Makefiles" -DVD_WINDOWS_DWARF=ON
cmake --build build -j4
```

被调试程序用 MinGW 加 `-g -O0` 编译即可把 DWARF 段嵌入 PE。MSVC 的 PDB 暂不支持。

### 4.3 Windows 下的使用前提

- attach 其它用户进程或注入 DLL 需要管理员权限（`SeDebugPrivilege`）。
- PPL（如 `lsass`）即使管理员也打不开。
- 交互用 `fgets`，没有 Tab 补全与历史。

---

## 5. CI 矩阵

| Job | 运行环境 | 做什么 |
|---|---|---|
| `linux-full` | ubuntu-latest | 安装完整依赖 → 运行 `tests/run_tests.sh`（209 项）→ 上传 Linux 二进制 |
| `linux-minimal` | ubuntu-latest | `-DVD_WITH_DWARF=OFF` 构建 → `break/run/regs` 冒烟 |
| `windows-cross` | ubuntu-latest | `scripts/build-windows.sh --cross` → `file` 校验 → 上传 exe |
| `windows-native` | windows-latest + MSYS2 | MinGW-w64 基础构建（不开 PE DWARF）→ `help break` 基础验证 → 上传 exe |
| `pe-dwarf` | ubuntu-latest | `tests/run_pe_dwarf_test.sh` 验证 PE 内嵌 DWARF 变量解码与 RVA 归一化 |

CI 在每次推送 `main` 和 PR 时触发；`v*` 标签触发 Release 工作流。

Linux 的 `linux-full`、`pe-dwarf` 以及 Release 的 `build-linux` 都会先执行复合 Action `.github/actions/setup-libdwarf`，从源码构建 libdwarf 20210528 并通过环境变量注入头文件/库路径，避免发行版新版 libdwarf 的 API 漂移。

> 注意：`windows-cross` 与 `windows-native` 验证的是构建与基础命令，不等同于在真机 Windows 上跑完 209 项端到端测试。端到端注入/函数调用回归在 POSIX 侧完成。

---

## 6. QEMU 裸机验证

`tools/vm/` 是一套独立验证：把真实的 Veridoc PE 代码通过 QEMU `fw_cfg` 喂给自制 Multiboot 加载器，在**裸机长模式**下加载、解析、执行。全程没有 Windows、gdb 或 wine。

### 6.1 运行

```bash
cd tools/vm
bash build.sh
bash run.sh
```

需要 `x86_64-w64-mingw32-gcc`、多目标 `as`/`ld`、`objcopy`、`python3`、`qemu-system-x86_64`。

### 6.2 构建链路

1. 用 MinGW 编 Veridoc 核心源文件成 `veridoc.dll`，只暴露 `vd_version` / `vd_create` / `vd_now_us` 三个导出；
2. 64 位部分先用 `ld -m elf_x86_64 -T link64.ld` 链到 `0x200000`，再 `objcopy -O binary` 取原始字节；
3. Python 把字节写成 `k64_blob.h`；
4. 32 位加载器（`entry32.S`、`loader.c`、`fwcfg.c`、`longmode.c`、`gdt64.S`）用 `ld -m elf_i386 -T link.ld` 链成 `vdtest.elf`；
5. QEMU 从 `vdtest.elf` 启动，通过 `fw_cfg` 注入 DLL。

**为什么分两段链接**：Multiboot 装载器只认 ELF32。若把 x86-64 目标文件塞进 `-m elf_i386` 链接，`objcopy` 转成 ELF32 容器时会丢掉 `.rela.text` 里的 `R_X86_64_32S` / `PLT32` 重定位，进长模式后字符串指针全部指向 0 附近，打印只剩 `0x`。

### 6.3 两个必须记住的坑

| 现象 | 原因 | 修法 |
|---|---|---|
| 加载器报“无导出表”，`rva=0` | `.def` 直接写在 gcc 命令行，被当成输入文件 | 必须写 `-Wl,export.def` |
| 节展开正常但导出表全是 0 | MinGW 默认 `ImageBase` 超 32 位，裸机用 `u32` 截断 | 链接时加 `-Wl,--image-base,0x400000` |

### 6.4 实测输出（节选）

```
[PE] 导出名称数=3
[PE] 导入 ADVAPI32.dll 3 个函数
[PE] 导入 KERNEL32.dll 40 个函数
[PE] 导入 msvcrt.dll 44 个函数
[vdtest] 已发布 3 个导出符号到共享槽
==================================================
 Veridoc on bare metal (QEMU, no Windows image)
==================================================
[K64] CR0=0x0000000080000011 CR4=0x0000000000000020 PAE=1
[K64] PE 映像基址=0x0000000000400000 ImageBase=0x00400000
[K64] 导出符号数=3
[K64] vd_version 地址=0x0000000000402ce0
[K64] veridoc 版本 = 0.2.2
[K64] 完成
```

`veridoc 版本 = 0.2.2` 是真实的 PE 代码在长模式下跑出来并返回的字符串，不是硬编码。它同时证明 PE 头解析、节展开、导出表、导入桩、32→64 切换和跨映像调用都正确。

导出只留 3 个是有意的：导出表越小，越能确认加载器是在“按名字查表”，而不是碰巧扫到一段能跑的代码。

### 6.5 已知边界

`vd_create()` 依赖 CRT 初始化（TLS、`__main`、真实 API 导入），裸机环境不具备，默认不调用。可通过 `opt/call_create` 自行尝试，但不保证成功。

---

## 7. 测试与发布

### 7.1 本地测试

```bash
./tests/run_tests.sh              # Linux 端到端（209 项 / 40 组）
./tests/run_pe_dwarf_test.sh      # PE 内嵌 DWARF harness（需 mingw-w64）
```

详见 [TESTING.md](TESTING.md)。

### 7.2 打标签触发 Release

```bash
git tag -a v0.2.2 -m "Veridoc 0.2.2 final"
git push origin v0.2.2
```

`.github/workflows/release.yml` 会：

1. 构建 Linux 完整版二进制；
2. 交叉编译 Windows x64 二进制；
3. 创建 GitHub Release，上传 `veridoc-linux-x86_64` 与 `veridoc-windows-x86_64.exe`，并自动生成 Release Notes。

归档版已经带有 `v0.2.2` 标签。

---

## 8. 常见构建故障

| 现象 | 原因 | 处理 |
|---|---|---|
| `-ldl: No such file` | Windows 分支误链 POSIX 库 | 保持 `CMakeLists.txt` 的 `if(WIN32)` 分支 |
| `SIGTRAP undeclared` | Windows 没有 POSIX 信号常量 | Windows 后端用数字 `5` |
| DWARF 相关符号 undefined | 没找到 libdwarf 却编了 `dwarf_vars.c` | 让 CMake 走 `dwarf_stub.c` 降级路径 |
| 交叉编译产物无法运行 | 在 Linux 上直接执行 `.exe` | 用 CI 的 Windows native job 或真实 Windows/QEMU |
| QEMU 输出字符串变成 `0x` | 64 位 blob 重定位丢失 | 按 §6.2 分两段链接 |
| CI 端到端测试偶发失败 | `ptrace_scope` 限制 | CI 已尝试 `sysctl -w kernel.yama.ptrace_scope=0`；本机需自行放宽 |

---

## 9. 归档后如何取用

代码已冻结在 `v0.2.2` 快照。推荐方式：

1. 直接克隆归档仓库，或从 Release 下载预编译二进制；
2. 需要离线审计时，使用随归档生成的源码压缩包；
3. 需要二次开发时，fork 后自行维护——归档版不再接受 PR 或 issue 修复。

继续读：[WINDOWS_INJECTION.md](WINDOWS_INJECTION.md) 或 [TESTING.md](TESTING.md)。
