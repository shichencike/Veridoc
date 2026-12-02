# Veridoc 测试与验证矩阵

> 版本 0.2.2 · 最终归档版<br>
> 本文说明“哪些能力是实测过的”，以及如何在归档快照上重跑验证。

---

## 1. 测试哲学

Veridoc 的端到端测试不做单元测试式的桩替身，而是**真的启动调试器、真的调试目标进程、真的断言终端输出**：

```bash
OUT=$(printf 'break factorial\nrun\ncontinue\nwhere\nquit\n' | timeout 15 ./veridoc examples/demo 2>&1)
check "停在 factorial" "$OUT" "函数: factorial"
```

两个辅助函数：

| 函数 | 用途 |
|---|---|
| `check name output pattern` | 去 ANSI 颜色码后 `grep`，命中即 +1 |
| `check_count name output pattern min` | 统计匹配行数是否达到下限，用于“多次命中”“多行输出”类断言 |

每个测试组打印 `[测试 N] ...`，每组可包含多条 `check`。归档版共 **40 个测试组 / 209 项断言**。

---

## 2. 怎么跑

### 2.1 端到端测试

```bash
cd /path/to/Veridoc
./tests/run_tests.sh
```

脚本会：

1. `cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Release`
2. `cmake --build build-cmake -j4`
3. 把二进制复制为 `./veridoc`
4. 编译 `examples/demo`
5. 依次跑 40 组测试
6. 最后打印 `PASS=209 FAIL=0`

需要 Linux x86-64、完整依赖（libelf/libdwarf/Capstone/readline）与 ptrace 权限。CI 会尝试 `sysctl -w kernel.yama.ptrace_scope=0`；本机若受限需自行放宽。

### 2.2 PE DWARF harness

```bash
./tests/run_pe_dwarf_test.sh
```

用 MinGW 把 `examples/demo.c` 编成带 DWARF 的 PE，再用 `tests/pe_dwarf_harness.c` 直接调用 `src/platform/posix/dwarf_vars.c`，验证：

- PE 内嵌 DWARF 变量解码；
- VA → RVA 归一化；
- 全局变量能从 CU 顶层 `DW_TAG_variable` 中取出。

需要 `x86_64-w64-mingw32-gcc`、`libdwarf`、`libelf`。

### 2.3 QEMU 裸机验证

```bash
cd tools/vm && bash build.sh && bash run.sh
```

见 [WINDOWS_INJECTION.md §8](WINDOWS_INJECTION.md)。

---

## 3. 40 个测试组

| # | 场景 | 覆盖点 |
|---|---|---|
| 1 | 断点命中与源码定位 | `break` / `run` / `where` / prologue 跳过 |
| 2 | 调用栈与寄存器 | `backtrace` / `regs` |
| 3 | 反汇编 | `disasm` 输出与地址 |
| 4 | 单步与 print | `step` / `print` |
| 5 | 断点信息与文档 | `info break` / `help` |
| 6 | DWARF 局部变量求值 | `print n` 类型格式化 |
| 7 | 多帧变量选择 | `frame` / `up` / `down` |
| 8 | `info locals` 与 `set` | 列出/写回变量 |
| 9 | `set` 浮点与十六进制 | IEEE-754 / `0x` |
| 10 | C++ 符号反修饰 | mangled 名、`::` 定位、成员函数 |
| 11 | 结构体/嵌套成员 | `{x=..., y=...}` 摘要、`a.b.c` |
| 12 | 指针成员 | `ptr->field` |
| 13 | `this` 指针 | `this->value_` |
| 14 | 数组 | 摘要、`arr[i]`、`p[i]`、写入 |
| 15 | `std::vector` | 摘要、`v[i]`、元素类型 |
| 16 | `std::string` | SSO / 堆 / 空串、`s[i]` |
| 17 | 位域 | 读取、符号扩展、写入 |
| 18 | `std::map` | 红黑树中序遍历 |
| 19 | 条件断点 | 比较/逻辑/取模/永假跳过 |
| 20 | 监视点 | 写触发、`delete watch` |
| 21 | `print` 表达式 | 算术/比较/逻辑/寄存器 |
| 22 | `x` 内存查看 | hex + ASCII |
| 23 | `catch SIGSEGV` | 崩溃现场与回溯 |
| 24 | `list` | 行号/文件:行号/函数名/+/- |
| 25 | `until` / `tbreak` | 跳出循环、一次性断点 |
| 26 | 多线程 | 线程表、切换、all-stop |
| 27 | 源码级 / 指令级单步 | `step`/`next` 与 `stepi`/`nexti` 分离 |
| 28 | 有处理器的信号 | 继续后处理器照常执行 |
| 29 | 非 PIE | `-no-pie` 地址不误加基址 |
| 30 | 多目录工程 | 相对路径源码定位 |
| 31 | 停止后直接给位置 | 位置头 + 源码上下文 |
| 32 | `attach` / `detach` | 读值、改值、不杀进程 |
| 33 | `trace` | 执行路径写文件 |
| 34 | `source` | 命令脚本重放 |
| 35 | `debug` | 目标内调用函数、返回值 |
| 36 | `inject` | `.so` 真出现在目标映射表、目标存活、坏路径报错 |
| 37 | 全局变量表达式 | 算术/数组索引/条件断点中的全局变量 |
| 38 | `x` 表达式 / `display` / `condition` / `ignore` / `enable`/`disable` | 断点属性与自动显示组合 |
| 39 | `jump` / `info frame` | 改写 PC、帧详情 |
| 40 | `$rax` / `info registers` | 寄存器两种写法统一输出 |

---

## 4. 夹具一览

| 夹具 | 用途 |
|---|---|
| `vars.c` | 基础变量、行号、断点 |
| `demo.c` | 示例递归程序（`examples/`） |
| `array_demo.c` | 数组摘要与索引 |
| `bitfield_demo.c` | 位域读写与符号扩展 |
| `cond_demo.c` | 条件断点 |
| `cpp_demo.cpp` | C++ 名称反修饰、类、`this`、prologue |
| `crash_demo.c` | `SIGSEGV` 崩溃现场 |
| `globals_demo.c` | 全局变量 `counter` / `limit` / `table[4]` 与循环 |
| `inject_hook.c` | 被注入的 `.so` |
| `inject_target.c` | 注入/`debug` 的活目标 |
| `loop_demo.c` | `until` / `tbreak` 循环 |
| `ptr_demo.c` | `ptr->field` |
| `signal_demo.c` | 有处理器的信号 |
| `stl_demo.cpp` | `std::vector` / `std::string` |
| `stl_map_demo.cpp` | `std::map` |
| `string_demo.cpp` | 字符串 SSO / 堆 |
| `struct_demo.c` | 嵌套结构体 |
| `threads_demo.c` | 多线程 |
| `watch_demo.c` | 数据断点 |
| `proj/` | 多目录工程（`src/`、`include/` 相对路径） |

---

## 5. CI 覆盖映射

| CI Job | 对应本地命令 | 验证内容 |
|---|---|---|
| `linux-full` | `tests/run_tests.sh` | 209 项全量 |
| `linux-minimal` | `cmake ... -DVD_WITH_DWARF=OFF` + `break/run/regs` | 降级构建冒烟 |
| `windows-cross` | `scripts/build-windows.sh --cross` | Win32 后端可构建、产物非空 |
| `windows-native` | MSYS2 + 基础构建 + `help break` | 原生构建、内建文档可用（MSYS2 MINGW64 无 libdwarf 包） |
| `pe-dwarf` | `tests/run_pe_dwarf_test.sh` | PE DWARF 变量解码 |

详见 [BUILD_AND_CI.md §5](BUILD_AND_CI.md)。

---

## 6. 验证等级说明

| 等级 | 含义 | 例子 |
|---|---|---|
| **端到端实测** | 真实启动调试器与目标的断言 | 209 项中的绝大多数 |
| **Harness 实测** | 直接调用库代码验证解码 | PE DWARF 归一化 |
| **裸机实测** | QEMU 里真实 PE 代码执行 | 版本字符串返回 |
| **构建验证** | 只保证能编出产物 | Windows CI 两条线 |
| **仅代码实现** | 有实现与文档，但无自动化真机回归 | Windows DLL 注入、Win64 `debug` |

归档文档保留这个分级，是为了让“能做什么”和“测到什么程度”不再混为一谈。

---

## 7. 如何新增测试

1. 在 `tests/fixtures/` 加夹具，尽量 `-g -O0` 编译，保证行号与局部变量稳定。
2. 在 `tests/run_tests.sh` 末尾追加 `[测试 N]`，用 `OUT=$(printf ... | timeout ... ./veridoc ...)` 捕获输出。
3. 用 `check` / `check_count` 断言**稳定子串**，不要断言完整地址或耗时。
4. 更新 `docs/USER_MANUAL.md` 的命令说明与 `README.md` 的测试数。
5. 跑完整 `./tests/run_tests.sh`，确认 `FAIL=0`。

> 归档版不再接受新增测试。若 fork 后继续开发，请维持“代码 + 文档 + 测试”三件套原则。

---

## 8. 最终验证结论

- **Linux 完整路径**：209 项端到端断言全部通过。
- **Linux 精简路径**：无 DWARF 构建与基础断点/寄存器通过。
- **Windows 路径**：交叉编译与 MSYS2 原生构建通过；PE DWARF harness 通过；真机端到端注入未纳入 CI。
- **裸机路径**：QEMU 长模式真实 PE 代码返回 `veridoc 版本 = 0.2.2`。
- **文档路径**：每条命令均有内建 `help` 文档，且本手册逐条展开。

这就是归档版的可复现基线。
