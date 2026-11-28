# Veridoc（真本文档）

> 更符合人类的原生调试器，文档更精确。

Veridoc 是一个**用纯 C 编写、基于 Linux ptrace 的调试器**——**完全不依赖 gdb**。
它提供贴近人类表达的命令、干净的结构化输出，以及每条命令的精确内建文档。

## 名字由来

- **veri-**：取自 *veritas*（真实、精确）
- **doc**：文档
- 寓意：调试信息真实精确，命令文档完备可信

## 核心特性

- **原生实现**：直接调用 `ptrace`，不 fork/exec gdb，不解析 gdb 输出
- **软件断点**：INT3（0xCC）机制，支持函数名 / 十六进制地址 / 文件:行号三种定位
- **PIE 支持**：自动解析 `/proc/<pid>/maps` 计算加载基址，兼容现代编译器的默认 PIE 输出
- **源码级定位**：通过 libdwarf 解析 DWARF 行号表，地址精确映射到 `文件:行号`
- **调用栈回溯**：基于帧指针链，显示层级、地址、函数名与源码位置
- **反汇编**：基于 binutils libopcodes，逐条指令带地址输出
- **精确文档**：`help <命令>` 给出用法、说明与示例，与实际实现逐一对应
- **Tab 补全**：命令名自动补全

## 构建

依赖：`libdwarf-dev`、`libelf-dev`、`binutils-dev`、`libreadline`。

```bash
sudo apt-get install -y libdwarf-dev libelf-dev binutils-dev libreadline-dev
make
```

生成可执行文件 `./veridoc`。

## 使用

```bash
# 编译一个带调试信息的示例程序
gcc -g -O0 -o examples/demo examples/demo.c

# 启动调试器（可直接带可执行文件路径）
./veridoc examples/demo
```

进入交互后：

```
veridoc> break factorial       # 在 factorial 函数设断点
veridoc> run                   # 启动程序，停在入口
veridoc> continue              # 运行到断点
veridoc> where                 # 查看当前位置（函数 + 源码行号）
veridoc> backtrace             # 查看调用栈
veridoc> regs                  # 查看寄存器
veridoc> disasm 24             # 反汇编当前位置 24 字节
veridoc> step / next / finish  # 单步进入 / 跳过 / 运行到返回
veridoc> print rax             # 求值寄存器 / 符号 / 十六进制常量
veridoc> info break            # 查看断点列表
veridoc> delete 1              # 删除 1 号断点
veridoc> help break            # 查看 break 命令的精确文档
veridoc> quit                  # 退出
```

## 命令一览

| 命令 | 别名 | 说明 |
|---|---|---|
| `load` | | 加载可执行文件并解析符号与调试信息 |
| `run` | | 启动被调试程序 |
| `break` | `b` | 设置断点 |
| `info break` | | 列出断点 |
| `delete` | | 删除断点 |
| `continue` | `c` | 继续运行 |
| `step` | `s` | 单步进入 |
| `next` | `n` | 单步跳过 |
| `finish` | | 运行到函数返回 |
| `backtrace` | `bt` | 调用栈 |
| `regs` | | 寄存器 |
| `disasm` | | 反汇编 |
| `print` | `p` | 表达式求值 |
| `where` | | 当前位置 |
| `help` | `h` | 命令文档 |
| `quit` | `q` | 退出 |

## 测试

```bash
./tests/run_tests.sh
```

端到端验证断点、源码定位、调用栈、寄存器、反汇编、单步、print 与文档系统。

## 作为库使用

公共 API 在 `include/veridoc.h`，核心是 `vd_debugger_t`：

```c
#include "veridoc.h"

vd_debugger_t *dbg = vd_create();
vd_load(dbg, "./examples/demo");
vd_break(dbg, "factorial");
vd_run(dbg);
vd_continue(dbg);

vd_regs_t regs;
vd_get_regs(dbg, &regs);
printf("rip = 0x%llx\n", regs.rip);

vd_destroy(dbg);
```

## 实现结构

| 文件 | 职责 |
|---|---|
| `src/debugger.c` | ptrace 进程控制、寄存器/内存访问、断点命中处理 |
| `src/breakpoint.c` | 软件断点插入/移除/激活 |
| `src/elf_info.c` | ELF 符号表解析 |
| `src/dwarf_info.c` | DWARF 行号表解析 |
| `src/pie.c` | PIE 加载基址解析 |
| `src/api.c` | 公共 API、调用栈、反汇编、表达式求值 |
| `src/docs.c` | 精确内建文档 |
| `src/main.c` | 交互式 CLI |

## 许可证

MIT
