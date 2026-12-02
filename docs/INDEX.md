# Veridoc 文档总索引

> 版本：**0.2.2**（最终冻结版）<br>
> 状态：**项目已冻结**。代码、文档、测试与验证工具停在同一个提交，不再接受功能变更（GitHub 仓库只读归档状态见 [ARCHIVE_NOTICE §7](ARCHIVE_NOTICE.md)）。<br>
> 本文是整套文档的入口；如果只记一个地址，记这里。

---

## 1. 文档地图

| 文档 | 面向谁 | 主要内容 | 建议阅读顺序 |
|---|---|---|---|
| [README.md](../README.md) | 所有人 | 项目定位、特性总览、5 分钟上手、命令速查、能力矩阵 | ① |
| [USER_MANUAL.md](USER_MANUAL.md) | 日常使用者 | **逐命令详解**、完整工作流、表达式语法、输出解读、排错 | ② |
| [ARCHITECTURE.md](ARCHITECTURE.md) | 想读懂/改造源码的人 | 模块划分、状态机、断点引擎、双后端实现、DWARF/CFI、注入与调用原语 | ③ |
| [BUILD_AND_CI.md](BUILD_AND_CI.md) | 构建/打包/发布者 | 依赖、CMake 选项、Linux/Termux/Windows 构建、CI 矩阵、Release 流程 | ④ |
| [WINDOWS_INJECTION.md](WINDOWS_INJECTION.md) | Windows 逆向/注入方向 | PE 导出表、句柄与权限、Win64 桩代码、DLL 注入、函数调用、裸机 QEMU 验证 | ⑤ |
| [TESTING.md](TESTING.md) | 维护者/审计者 | 209 项端到端测试、40 个场景组、PE DWARF harness、裸机验证、如何新增测试 | ⑥ |
| [FAQ_AND_LIMITATIONS.md](FAQ_AND_LIMITATIONS.md) | 评估是否采用的人 | 与 gdb 的真实差异、能力边界、不适用场景、诚实结论 | ⑦ |
| [DEBUGGING_EXPERIENCE.md](DEBUGGING_EXPERIENCE.md) | 想看实战证据的人 | C++、Lua 5.4、STL、位域的真实调试记录与 gdb 对照 | 旁路 |
| [ARCHIVE_NOTICE.md](ARCHIVE_NOTICE.md) | 归档审计者 | 最终快照包含什么、为何归档、如何取用产物 | ⑧ |

如果只想快速解决一个具体问题，用下面的“按需索引”。

---

## 2. 按需索引

### 我想……

| 目标 | 去哪里 |
|---|---|
| 启动并打第一个断点 | [USER_MANUAL.md](USER_MANUAL.md) §3 |
| 查某条命令怎么用 | [USER_MANUAL.md](USER_MANUAL.md) §5 |
| 理解 `print` 为什么能读全局变量 | [USER_MANUAL.md](USER_MANUAL.md) §6.3 / [ARCHITECTURE.md](ARCHITECTURE.md) §7 |
| 写条件断点 / 忽略前 N 次命中 | [USER_MANUAL.md](USER_MANUAL.md) §5.4 |
| 调试崩溃现场 | [USER_MANUAL.md](USER_MANUAL.md) §5.18 |
| attach 一个已经跑起来的进程 | [USER_MANUAL.md](USER_MANUAL.md) §5.2 |
| 注入 DLL / .so | [USER_MANUAL.md](USER_MANUAL.md) §5.27 / [WINDOWS_INJECTION.md](WINDOWS_INJECTION.md) |
| 在目标进程里调用一个函数 | [USER_MANUAL.md](USER_MANUAL.md) §5.26 |
| 复现一次完整调试过程 | [USER_MANUAL.md](USER_MANUAL.md) §5.1 / §5.3 |
| 编译出 Windows 版 | [BUILD_AND_CI.md](BUILD_AND_CI.md) §4 |
| 跑 QEMU 裸机验证 | [BUILD_AND_CI.md](BUILD_AND_CI.md) §6 |
| 知道哪些能力是真实测过的 | [TESTING.md](TESTING.md) |
| 判断它能不能替代 gdb | [FAQ_AND_LIMITATIONS.md](FAQ_AND_LIMITATIONS.md) |

---

## 3. 三条阅读路线

### 路线 A：使用者（约 40 分钟）

1. [README.md](../README.md) 的特性总览与命令表
2. [USER_MANUAL.md](USER_MANUAL.md) 的 §3、§4、§5、§7
3. [DEBUGGING_EXPERIENCE.md](DEBUGGING_EXPERIENCE.md) 挑 1～2 个实战案例看

读完后应该能独立做到：设断点、看源码、单步、改变量、看崩溃栈、attach 进程。

### 路线 B：源码贡献者（约 2 小时）

1. [ARCHITECTURE.md](ARCHITECTURE.md) 全文
2. `include/veridoc.h`（公共 API 契约）
3. `src/main.c`（CLI 分发）与 `src/api.c`（公共逻辑）
4. `src/platform/posix/backend.c` 与 `src/platform/windows/backend.c` 对照看
5. [TESTING.md](TESTING.md) → 跑一遍 `tests/run_tests.sh`

读完后应该能回答：一条 `break foo.c:12 if counter == 3` 从命令行到进程内存经历了哪些层。

### 路线 C：Windows 注入 / 逆向（约 1 小时）

1. [WINDOWS_INJECTION.md](WINDOWS_INJECTION.md) 全文
2. [ARCHITECTURE.md](ARCHITECTURE.md) 的 §9（注入与调用原语）
3. [BUILD_AND_CI.md](BUILD_AND_CI.md) 的 QEMU 裸机章节
4. `tools/vm/loader.c`、`tools/vm/k64.c`

读完后应该能解释：为什么不用 `CreateRemoteThread`，为什么 `.def` 要写 `-Wl,export.def`，为什么 `ImageBase` 必须低 32 位。

---

## 4. 术语速查

| 术语 | 在本文档里的含义 |
|---|---|
| **RVA** | Relative Virtual Address，相对映像基址的地址。PE 导出表与 COFF 符号常给 RVA。 |
| **PIE** | Position Independent Executable。运行时地址 = ELF 中的相对地址 + 加载基址。 |
| **load base** | 运行时加载基址。非 PIE 为 0；PIE / PE 由 `vd_load_base()` 计算。 |
| **CFA** | Canonical Frame Address，DWARF CFI 里的规范帧基址。`fbreg`/`call_frame_cfa` 依赖它。 |
| **DWARF location** | 描述“变量在哪里”的一串操作码（`fbreg`、`breg`、`deref`、`stack_value` 等）。 |
| **INT3 / 0xCC** | x86 软件断点指令。命中时 CPU 产生 `SIGTRAP`（Windows 映射为异常码 → 5）。 |
| **DR0–DR3** | x86 调试寄存器，硬件数据断点（watch/rwatch/awatch）用。 |
| **shadow space** | Win64 调用约定里调用方必须预留的 32 字节参数影子空间。 |
| **all-stop** | 多线程下断点命中时冻结全部线程，避免断点字节恢复窗口期被别的线程漏过。 |
| **桩（stub）** | 写进目标进程的一小段机器码，用来在执行流中临时插入一次函数调用。 |
| **焦点线程 / 焦点帧** | `thread` / `frame` 选中的上下文，`print`、`backtrace`、`list` 都作用于它。 |

---

## 5. 文档约定

- 命令用反引号包裹：`break factorial`。
- 交互式示例以 `veridoc>` 开头；程序自身输出不加前缀。
- `<...>` 表示必填参数，`[...]` 表示可选参数，`|` 表示任选其一。
- “实测”表示有端到端测试或可复现实验支撑；“已实现但未真机验证”会在正文明确标出。
- 输出示例里的地址、命中次数和耗时均为真实运行时的样例，不是固定值。

---

## 6. 最终状态一句话

Veridoc 是一个**自己完全掌握、命令和文档完全自定义、可做 gdb 不做方向的实验型原生调试器**。它不是 gdb 的替代品，也不打算成为它；归档即表示这套能力与文档已经冻结在一个可复现的快照里。

继续读：[USER_MANUAL.md](USER_MANUAL.md)。
