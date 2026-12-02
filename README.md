# Veridoc（真本文档）

[![CI](https://github.com/shichencike/Veridoc/actions/workflows/ci.yml/badge.svg)](https://github.com/shichencike/Veridoc/actions/workflows/ci.yml)

> 更符合人类的原生调试器，文档更精确。<br>
> **状态：项目已冻结（v0.2.2）**。代码、文档、测试冻结在同一快照，详见 [归档说明](docs/ARCHIVE_NOTICE.md)。

Veridoc 是一个**用纯 C 编写、完全不依赖 gdb 的跨平台原生调试器**：

- **Linux / Termux(Android)**：基于 `ptrace` + ELF + DWARF 后端
- **Windows**：基于 Win32 Debug API + PE 后端

它提供贴近人类表达的命令、干净的结构化输出，以及每条命令的精确内建文档。

## 名字由来

- **veri-**：取自 *veritas*（真实、精确）
- **doc**：文档
- 寓意：调试信息真实精确，命令文档完备可信

## 核心特性

- **跨平台**：平台抽象层 + 两套原生后端（POSIX ptrace / Windows Debug API），CMake 统一构建
- **完全原生**：不 fork/exec gdb，不解析任何外部调试器输出
- **软件断点**：INT3（0xCC）机制，支持函数名 / 十六进制地址 / 文件:行号三种定位
- **条件断点**：`break <位置> if <条件表达式>`，仅当条件在当前帧求值为真才停下；支持算术（`+ - * / %`）、比较（`== != < > <= >=`）、逻辑（`&& || !`）、括号，以及局部变量、全局变量与 `.` / `->` / `[i]` 路径
- **监视点（数据断点）**：`watch` / `rwatch` / `awatch` 基于 x86 调试寄存器 DR0-DR3，变量被写入或读取时自动停下；表达式语法与 `print` 一致，最多 4 个硬件槽位
- **信号语义（与 gdb 一致）**：进程收到信号时调试器先看到一次停止并报告位置（`where` 直接给出函数、行号和源码）；`continue` 时把信号交还给程序——装了处理器的信号（`raise(SIGALRM)`、`SIGUSR1` 等）由内核重新投递，处理器照常执行；没有处理器的信号按默认动作处理（`SIGSEGV` 终止进程，所以要先看清现场再继续）。调试器自行接管默认动作信号，避免"一继续进程就消失"
- **信号捕获（崩溃调试）**：`catch <信号名|编号>` 在被调试进程收到指定信号（如 `SIGSEGV`、`SIGFPE`）时停在信号现场并计入命中次数，可立即 `backtrace` / `where` / `print` 检查崩溃时的调用栈与变量；POSIX 用 ptrace 信号拦截，Windows 将异常码映射为统一信号编号
- **until / tbreak**：`until` 在当前函数内运行到行号更大的下一条语句，一步跳出循环；`tbreak` 为一次性断点，命中一次后自动删除。二者内部共享临时断点机制，`until` 期间自动跳过循环体断点的重复命中（与 gdb 行为一致）
- **多线程调试**：`info threads` 列出全部线程（编号 / 系统 TID / 状态 / 当前位置，`*` 标记当前线程），`thread <N>` 切换焦点线程后 `print` / `backtrace` / `list` 均作用于该线程。POSIX 端用 `PTRACE_O_TRACECLONE` 跟踪 clone 出的新线程，命中断点时 all-stop 冻结其余线程，避免恢复断点字节的窗口期内其它线程漏过同一断点
- **行级 / 指令级单步**：`step` / `next` 前进到下一行源码（无行号信息时自动退化为单条指令），`next` 遇函数调用整体跳过；`stepi` / `nexti` 按机器指令前进，`nexti` 在 call 处运行到返回。行级单步由「重复指令级单步直到 DWARF 行号变化」实现，与 gdb 语义一致
- **PIE / ASLR 支持**：自动计算加载基址（POSIX 读 `/proc/<pid>/maps` 并按完整路径精确匹配映射行，Windows 读 PE 映像基址）；`-no-pie` 的普通可执行文件按绝对地址处理，不再被误加基址
- **源码级定位**：POSIX 端通过 libdwarf 解析 DWARF 行号表；Windows 端可选解析 PE 内嵌 DWARF（Termux 无 libdwarf 时自动降级）
- **源码查看**：`list` 直接展示源文件上下文，当前执行行用 `=>` 标记；支持行号、`文件:行号`、函数名定位与 `+` / `-` 翻页，停在哪里就能看到哪里。停下来的第一行就给出 `函数 at 文件:行号`，`where` 在位置信息后直接打印源码上下文
- **多目录工程**：DWARF 里的相对路径（`src/foo.c`、`../lib/x.c`）按 `DW_AT_comp_dir` 补全，仍不可读时按"文件名 + 公共父目录"在行号表里反查，从任何工作目录都能正确定位源码
- **附加到运行中的进程**：`attach <pid>` 直接接管已在跑的程序，先按进程映像路径装载符号再附加，因此同样能看源码行、读全局变量、`set` 改值。Windows 下自动启用 `SeDebugPrivilege`（需管理员），受保护进程（PPL）除外；`detach` / `quit` 时先写回断点原字节再放手，目标进程继续独立运行，不会被杀
- **执行路径记录（trace）**：`trace on <文件>` 后每一次停止都写一行——序号、相对时间、线程、事件（run/continue/step/next/finish/attach/signal）、地址、函数与源码行。每行立即 flush，崩溃也不丢最后几条；事后看文件就是一条可复现的执行路径
- **命令脚本重放**：`source <文件>` 逐行执行预先写好的命令（`#` 为注释，遇 `quit` 只结束脚本），配合 `trace` 就能把"程序怎么跑 + 我敲了什么"完整复现一次调试
- **全局变量读写**：查找顺序是"当前帧局部/参数 → DWARF 全局变量 → 符号表"三段，最后那段让没有 `-g` 的程序也能读全局。这三段查找与 `print`、条件断点、监视点共用同一条路径——所以 `counter + 1`、`table[3]`、`break foo.c:12 if counter == 3` 里的全局变量都能解析，不是只有裸写 `p counter` 才行。MinGW 有个坑：全局变量是**静态符号**，根本不写进 COFF 符号表，只能从 DWARF 的编译单元顶层 `DW_TAG_variable` 里捞——所以 Windows 侧把全局变量单独挂在一个伪作用域（`<globals>`）下，与局部变量分开查，同名时局部优先（符合 C 的作用域规则）。`p counter` 直接给值、`set counter = 4242` 直接写回内存——attach 到没有局部变量的循环体里也能改值
- **DLL / .so 注入**：`inject <路径>` 把动态库塞进正在调试的进程——在目标里申请一块可执行内存（Windows `VirtualAllocEx`，POSIX 远程 `mmap`），写一段调用桩，改 `rip`/`rsp` 借当前线程跑一次 `LoadLibraryW` / `dlopen`，桩尾 `int3` 停回调试器后读回模块句柄，再把寄存器与栈完整还原。不创建远程线程，因此不依赖 `CreateRemoteThread`；注入后现场干净，可以接着 `continue`
- **函数调用（可复现性）**：`debug <函数名> [参数...]` 让目标进程自己执行一次指定函数并取回返回值，最多 4 个整数参数。用来复现"这个函数在参数 X 下返回什么"，或者手工触发只在该进程里才有效的内部函数——这正是"让程序执行对应命令与代码"的落点
- **局部变量求值**：`print <变量>` 通过 DWARF location 表达式精确定位栈上/寄存器中的局部变量与参数，结合 CFI 解释器计算 CFA，按类型（有符号/无符号/浮点/指针）格式化
- **多帧变量选择**：`frame` / `up` / `down` 选择调用栈中的任意帧，`print` 按当前帧上下文求值，`backtrace` 用 `=>` 标记当前帧
- **变量查看与写入**：`info locals` 一次列出当前帧全部可见变量，`set <变量> = <值>` 按 DWARF 位置写回进程内存（支持十进制、十六进制与浮点）
- **复合类型展开**：结构体/类显示为聚合摘要 `{x = 3, y = 7}`，数组显示为 `[10, 20, 30, 40]`；支持 `obj.field`、`obj.sub.field`、`ptr->field`、`this->field`、`arr[i]`、`obj.arr[i].field` 与 `p[i]` 路径读写；继承基类偏移按 DWARF 累加
- **STL 容器**：`std::vector<T>` 显示为 `[10, 20, 30]`，元素个数运行时由 `_M_finish - _M_start` 算出；支持 `v[i]`、`v[i].field` 读写，元素可为基础类型、浮点或结构体；沿继承链提取内部指针，无需 libstdc++ 运行时
- **STL 字符串**：`std::string` 显示为带引号的 `"text"`，自动区分 SSO 短串与堆分配长串，支持 `s[i]` 字符索引与 `vector<string>` 展开；纯 DWARF + 内存读取，不执行被调试进程代码
- **关联容器**：`std::map<K,V>` 中序遍历红黑树显示为 `{k1 => v1, k2 => v2}`（键有序），键值可为整数/字符串/结构体；从 `_Val` 模板参数动态加载 pair 类型
- **位域**：按 DWARF `bit_size`/`bit_offset` 提取，有符号位域正确符号扩展，`set` 采用读-改-写不影响相邻位；纯标准 C 移位掩码实现，无编译器私有扩展
- **调用栈回溯**：基于帧指针链，显示层级、地址、函数名与源码位置
- **统一反汇编**：基于 Capstone，三平台一致，逐条指令带地址输出
- **表达式求值**：`print` 除变量与路径外，还支持 C 风格算术（`+ - * / %`）、比较、逻辑与寄存器操作数，如 `print i * 2 + 1`、`print rax + 1`
- **内存查看**：`x <地址|寄存器> [字节数]` 以十六进制 + ASCII 转储任意进程内存，便于检查指针指向与原始布局
- **精确文档**：`help <命令>` 给出用法、说明与示例，与实际实现逐一对应
- **Tab 补全**：readline 可用时自动补全命令（Windows/精简环境用 fgets 交互）

## 构建（三平台）

统一使用 **CMake**。依赖：`libelf-dev`、`libdwarf-dev`（可选）、`libcapstone-dev`、`libreadline-dev`（可选）。

### Linux

```bash
sudo apt-get install -y cmake libelf-dev libdwarf-dev libcapstone-dev libreadline-dev
cmake -S . -B build && cmake --build build -j4
./build/veridoc examples/demo
```

缺少 libdwarf 时会自动降级为无源码行号模式（断点/反汇编/符号仍可用）。

### Termux (Android)

```bash
pkg install -y clang cmake make libelf libcapstone
bash scripts/build-termux.sh
./build-termux/veridoc examples/demo
```

脚本默认关闭 DWARF 以适配 Termux 依赖情况；若已安装 libdwarf 可开启。
注意：部分 Android 设备的 seccomp/SELinux 可能限制 ptrace，需设备允许调试。

### Windows

方式一，在 Windows 上原生构建（MSVC 或 MinGW）：

```bat
cmake -S . -B build && cmake --build build --config Release
```

方式二，在 Linux 上交叉编译（需 mingw-w64）：

```bash
bash scripts/build-windows.sh --cross
# 产物: build-win/veridoc.exe
```

Windows 后端使用 `CreateProcess(DEBUG_PROCESS)` + `WaitForDebugEvent` + `GetThreadContext`，
与 POSIX 后端提供完全相同的命令接口。若用 MinGW 编译目标程序并带 `-g`，DWARF 段会嵌入 PE；
在 MSYS2 安装 libdwarf 后可用 `-DVD_WINDOWS_DWARF=ON` 开启源码行号与局部变量求值：

```bash
pacman -S mingw-w64-x86_64-libdwarf
cmake -S . -B build -DVD_WINDOWS_DWARF=ON && cmake --build build
```

### 构建选项

| 选项 | 说明 |
|---|---|
| `VD_WITH_DWARF=OFF` | 关闭 POSIX DWARF（Termux 精简构建） |
| `VD_WINDOWS_DWARF=ON` | Windows 下启用 PE 内嵌 DWARF 行号与局部变量求值（需 libdwarf） |
| `VD_STATIC=ON` | 尽量静态链接（Linux） |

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
veridoc> break demo.c:8 if n > 3 && n % 2 == 0   # 条件断点
veridoc> watch total           # 变量被写入时停下（数据断点）
veridoc> run                   # 启动程序，停在入口
veridoc> continue              # 运行到断点
veridoc> where                 # 查看当前位置（函数 + 源码行号）
veridoc> backtrace             # 查看调用栈（=> 标记当前帧）
veridoc> list                  # 查看当前行前后的源码（=> 标记当前行）
veridoc> up / down / frame 1   # 切换当前帧
veridoc> regs                  # 查看寄存器
veridoc> disasm 24             # 反汇编当前位置 24 字节
veridoc> step / next / finish  # 源码级单步进入 / 跳过 / 运行到返回
veridoc> stepi / nexti         # 指令级单步（与 disasm 配合做汇编级调试）
veridoc> until                 # 运行到当前行之后（跳出循环）
veridoc> tbreak demo.c:30      # 一次性断点，命中后自动删除
veridoc> print rax             # 求值寄存器
veridoc> print n * 2 + 1       # 求值 C 表达式（变量/寄存器/算术/比较/逻辑）
veridoc> x rsp 32              # 查看栈内存（hex + ASCII）
veridoc> x $rbp-16 16          # 地址可用寄存器偏移表达式（$rsp+8、main+32）
veridoc> print n               # 求值局部变量（需 -g 编译）
veridoc> print p               # 结构体显示聚合摘要 {x = 3, y = 7}
veridoc> print line.a.y        # 嵌套成员路径
veridoc> print this->value_    # C++ 成员函数的 this->field
veridoc> print nums[2]         # 数组元素（也支持 p[i]、arr[i].field）
veridoc> print v               # std::vector 显示为 [10, 20, 30]
veridoc> print v[1]            # vector 元素（也支持 v[i].field）
veridoc> print s               # std::string 显示为 "text"（含 SSO/堆）
veridoc> print s[0]            # 字符串字符索引
veridoc> info locals           # 列出当前帧全部局部变量
veridoc> set n = 10            # 修改局部变量（支持十六进制/浮点）
veridoc> set p.x = 42          # 修改成员（也支持 ptr->field / this->field）
veridoc> set nums[2] = 99      # 修改数组元素
veridoc> set v[1] = 99         # 修改 vector 元素
veridoc> set s[0] = 72         # 修改字符串字符
veridoc> catch SIGSEGV         # 捕获段错误，停在崩溃现场
veridoc> jump demo.c:42        # 把 PC 挪过去，重跑这一段（不重启进程）
veridoc> info frame            # 当前帧的地址/帧基址/栈指针
veridoc> display n             # 每次停下自动打印 n
veridoc> display counter + 1   # 自动显示项也可以是表达式
veridoc> undisplay all         # 清空自动显示
veridoc> condition 2 i == 5    # 改已有断点的条件（不带表达式=清除）
veridoc> ignore 1 100          # 跳过断点 1 接下来 100 次命中
veridoc> disable 1             # 禁用断点但保留定义与条件
veridoc> enable all            # 重新启用全部断点
veridoc> info break            # 查看断点列表（含条件表达式）
veridoc> info watch            # 查看监视点列表
veridoc> info catch            # 查看信号捕获点
veridoc> info threads          # 查看线程列表（* 为当前线程）
veridoc> thread 2              # 切换到 2 号线程
veridoc> delete 1              # 删除 1 号断点
veridoc> delete watch 1        # 删除 1 号监视点
veridoc> delete catch 1        # 删除 1 号捕获点
veridoc> help break            # 查看 break 命令的精确文档
veridoc> quit                  # 退出
```

## 命令一览

| 命令 | 别名 | 说明 |
|---|---|---|
| `load` | | 加载可执行文件并解析符号与调试信息 |
| `run` | | 启动被调试程序 |
| `break` | `b` | 设置断点（支持 `if <条件>`） |
| `condition` | `cond` | 修改已有断点的条件，不带表达式表示清除 |
| `ignore` | | 忽略断点接下来的 N 次命中 |
| `enable` | `en` | 启用断点（`enable 2 3` / `enable all`） |
| `disable` | `dis` | 禁用断点但保留定义与条件 |
| `tbreak` | `tb` | 一次性断点，命中一次后自动删除 |
| `until` | `u` | 运行到当前行之后（跳出循环）或指定位置 |
| `watch` | | 设置写监视点（数据断点） |
| `rwatch` | | 设置读监视点（x86 实际为读写） |
| `awatch` | | 设置读写监视点 |
| `catch` | | 捕获信号，停在信号现场（如 `catch SIGSEGV`） |
| `info break` | | 列出断点 |
| `info watch` | | 列出监视点 |
| `info catch` | | 列出信号捕获点 |
| `info threads` | | 列出所有线程（当前线程用 `*` 标记） |
| `thread` | `th` | 切换当前线程 |
| `info frame` | | 当前帧的返回地址、帧基址、栈指针与源码位置 |
| `info locals` | | 列出当前帧局部变量 |
| `set` | | 修改当前帧局部变量 |
| `delete` | | 删除断点 / 监视点 / 捕获点 |
| `continue` | `c` | 继续运行 |
| `step` | `s` | 源码级单步进入（下一行，会进入被调函数） |
| `next` | `n` | 源码级单步跳过（下一行，跳过函数调用） |
| `stepi` | `si` | 指令级单步进入（一条机器指令） |
| `nexti` | `ni` | 指令级单步跳过（遇 call 运行到返回） |
| `finish` | | 运行到函数返回 |
| `jump` | `j` | 改写 PC 到指定位置（不重启进程，可重跑一段代码） |
| `backtrace` | `bt` | 调用栈 |
| `frame` | | 选择当前帧 |
| `up` | | 移动到上层帧 |
| `down` | | 移动到下层帧 |
| `regs` | | 寄存器（同 `info registers`） |
| `disasm` | | 反汇编 |
| `list` | `l` | 查看源码（行号/文件:行号/函数名/+/-） |
| `print` | `p` | 变量 / C 表达式求值（寄存器可写 `rax` 或 `$rax`） |
| `x` | | 查看原始内存（hex + ASCII），地址可用 `$rbp-16`、`main+8` 等表达式 |
| `display` | | 每次停下自动打印的表达式 |
| `undisplay` | | 移除自动显示项（`undisplay 1` / `undisplay all`） |
| `where` | | 当前位置 |
| `inject` | | 把 DLL / .so 注入当前调试的进程 |
| `debug` | | 在目标进程里调用函数并取回返回值 |
| `help` | `h` | 命令文档 |
| `quit` | `q` | 退出 |

### 注入/调用出问题时怎么排查

`inject` 和 `debug` 都要在目标进程里凭空执行一段机器码，出错时的现象往往只有一句"SIGSEGV"，看不出是哪一步。两个环境变量能把中间过程打出来：

| 变量 | 作用 |
| --- | --- |
| `VD_INJECT_TRACE=1` | 打印注入块的地址、桩地址、栈顶、装载函数地址、`fs_base`；失败时连带打印崩溃现场的 `rip`/`rsp`/`rbp` 与栈顶三个值 |
| `VD_INJECT_DEBUG=1` | 打印 `dlopen` 落在哪个库、本进程与目标进程的基址、算出的偏移 |

```bash
VD_INJECT_TRACE=1 VD_INJECT_DEBUG=1 veridoc
```

排查顺序一般是：先看 `loadlib` 地址是否落在目标进程某个 `r-xp` 段里（不对就是基址算错了），再看崩溃的 `rip` 是否落在映像之外（是的话多半跳到了坏指针）。

## 测试与 CI

```bash
./tests/run_tests.sh              # Linux 端到端测试（209 项）
./tests/run_pe_dwarf_test.sh      # PE 内嵌 DWARF 变量解码验证（需 mingw-w64）
```

端到端验证断点、源码定位、调用栈、寄存器、反汇编、单步、print、DWARF 局部变量求值、多帧变量选择、`info locals`、`set` 变量写入、C++ 符号反修饰与成员函数、结构体/嵌套成员展开、`ptr->field` 与 `this->field` 读写、数组摘要与 `arr[i]` / `p[i]` 索引读写、`std::vector` 摘要与 `v[i]` 索引读写、`std::string` 显示（SSO/堆/空串）与 `s[i]` 字符索引、位域读取/符号扩展/写入、`std::map` 红黑树遍历、条件断点（比较/逻辑/取模/永假跳过）、监视点写触发与删除、`print` C 表达式求值（算术/比较/逻辑/寄存器）、`x` 内存查看、`catch` 信号捕获与崩溃现场回溯、`list` 源码查看、`until` 跳出循环与 `tbreak` 一次性断点、多线程线程表与切换、源码级/指令级单步分离、信号语义（处理器存活 / 崩溃现场）、非 PIE 可执行文件、多目录工程的相对路径源码定位、attach 读写全局变量与 detach 存活、trace 执行路径记录、source 命令脚本重放、debug 函数调用返回值、inject 注入共享库（并确认 .so 真的出现在目标的映射表里、目标进程仍存活、路径不存在时如实报错）、全局变量在算术表达式/数组索引/条件断点里的求值、`x` 的寄存器偏移表达式、`display` 自动显示、`condition` 中途改条件、`ignore` 跳过命中、`enable`/`disable` 保留定义、`jump` 改写 PC 跳过循环、`info frame` 帧详情、`p $rax` 与 `info registers`（共 209 项）。

GitHub Actions 在每次推送到 `main` 和 PR 时自动运行五条验证线：

| Job | 内容 |
| --- | --- |
| `linux-full` | 完整依赖构建 + 209 项端到端测试 |
| `linux-minimal` | 无 DWARF 精简构建 + 冒烟测试（Termux 同类路径） |
| `windows-cross` | MinGW 交叉编译 Win32 Debug API 后端 |
| `windows-native` | MSYS2 原生构建（基础配置，未启用 PE DWARF）+ 基础验证 |
| `pe-dwarf` | MinGW PE 内嵌 DWARF 变量解码与 RVA 归一化 |

> Linux 侧 CI 固定从源码构建 libdwarf **20210528**：新版 libdwarf 已移除项目使用的 `dwarf_init` / `Dwarf_Locdesc` 等传统接口。MSYS2 MINGW64 当前没有 libdwarf 包，Windows 原生线只验证基础构建；PE DWARF 变量解码由 Linux 上的 `pe-dwarf` job 覆盖。

构建产物（Linux / Windows 二进制）会作为 Actions artifact 上传，可在工作流页面下载。

推送 `v*` 标签时，`release.yml` 会自动构建 Linux / Windows 二进制并创建 GitHub Release。

## 完整文档

本项目已冻结封存，完整文档集与代码、测试停在同一版本 `v0.2.2`：

| 文档 | 内容 |
|---|---|
| [docs/INDEX.md](docs/INDEX.md) | 文档总索引、按需入口、三条阅读路线、术语表 |
| [docs/USER_MANUAL.md](docs/USER_MANUAL.md) | **逐命令详解**、表达式/变量模型、输出解读、工作流与排错 |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | 模块划分、状态机、断点引擎、双后端、DWARF/CFI、注入原语 |
| [docs/BUILD_AND_CI.md](docs/BUILD_AND_CI.md) | 依赖、CMake 选项、Linux/Termux/Windows 构建、CI、QEMU、Release |
| [docs/WINDOWS_INJECTION.md](docs/WINDOWS_INJECTION.md) | PE 解析、权限、Win64 桩、DLL 注入、函数调用、裸机验证 |
| [docs/TESTING.md](docs/TESTING.md) | 209 项测试的 40 个场景组、夹具、验证等级 |
| [docs/FAQ_AND_LIMITATIONS.md](docs/FAQ_AND_LIMITATIONS.md) | 项目定位、与 gdb 的真实差异、能力边界、诚实结论 |
| [docs/ARCHIVE_NOTICE.md](docs/ARCHIVE_NOTICE.md) | 归档范围、最终验证基线、取用方式 |
| [docs/DEBUGGING_EXPERIENCE.md](docs/DEBUGGING_EXPERIENCE.md) | C++、Lua 5.4、STL、位域实战记录（含 gdb 对照） |

### 裸机验证（QEMU，不需要 Windows 镜像）

`tools/vm/` 是一套独立的验证手段：把一个真实的 Veridoc 构建（`veridoc.dll`）通过 QEMU 的 `fw_cfg` 喂给一个自制的 Multiboot 加载器，在**裸机长模式**下把它当普通 PE 文件加载、解析、执行——全程没有 Windows、没有 gdb、没有 wine。

```bash
cd tools/vm
bash build.sh      # 先用 mingw 编出 veridoc.dll，再：64 位部分独立链接 → 取原始字节 → 内嵌进 32 位加载器 → 链接镜像
bash run.sh        # 启动 QEMU，串口输出结果
```

实际输出（节选）：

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

`veridoc 版本 = 0.2.2` 是**真实的 PE 代码在长模式下跑出来并返回的字符串**，不是硬编码——这一条同时证明了 PE 头解析、节展开、导出表、导入桩、32→64 位切换、跨映像函数调用全部正确。

导出只有 3 个是有意为之：`export.def` 只暴露 `vd_version` / `vd_create` / `vd_now_us`，其余 API 在 `--exclude-all-symbols` 之外不导出——导出表越小，越能确认解析的是"按名字查表"而不是"碰巧扫到一段能跑的代码"。

构建上有两个坑值得记下，都是"链接成功但运行时全错"的类型：

| 现象 | 原因 | 修法 |
|---|---|---|
| 加载器报"无导出表"，`rva=0` | `.def` 直接写在 gcc 命令行上，被当成输入文件而不是导出规格 | 必须写成 `-Wl,export.def` |
| 节展开正常但导出表读出来全是 0 | MinGW 默认 `ImageBase` 是 `0x3b9xxxxxx`，超过 32 位；裸机加载器用 `u32` 截成 `0x730000`，节却按 RVA 展开到别处 | 链接时显式 `-Wl,--image-base,0x400000` |

加载器为什么值得单独做一遍：它要处理 PE32 与 PE32+ 的字段差异（`ImageBase` 是 4 字节还是 8 字节、thunk 数组一项是 4 字节还是 8 字节、数据目录偏移 96 还是 112），这些位置只要错一个字节，后面全盘皆错。裸机环境没有 `printf`、没有动态链接器，所有错误都只能靠自己打印出来。

已知边界：`vd_create()` 依赖 CRT 初始化（TLS、`__main`、真实 API 导入），裸机里不具备，默认不调用（`opt/call_create` 可自行试）。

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

```
include/veridoc.h          统一公共 API（平台无关）
src/
├── api.c                  公共 API、调用栈、表达式求值
├── docs.c / docs.h        精确内建文档
├── main.c                 交互式 CLI（readline / fgets）
├── util.c                 通用工具
└── platform/
    ├── breakpoint_common.c 断点管理公共逻辑
    ├── disasm_capstone.c   Capstone 统一反汇编
    ├── posix/              Linux / Termux 后端
    │   ├── backend.c       ptrace 进程控制、寄存器、内存
    │   ├── elf_info.c      ELF 符号解析
    │   ├── dwarf_info.c    DWARF 行号解析
    │   ├── dwarf_vars.c    ELF/PE 共用的 DWARF 变量/聚合类型(结构/数组/指针/STL 容器/位域)/CFI 解码
    │   ├── dwarf_stub.c    无 DWARF 降级桩
    │   ├── inject_posix.c  注入原语（远程 mmap 取可执行页 / dlopen 地址解析）
    │   └── pie.c           PIE 加载基址
    └── windows/            Windows 后端
        ├── backend.c       Win32 Debug API 进程控制
        ├── inject.c        注入原语（VirtualAllocEx / LoadLibraryW）
        ├── pe_info.c       PE/COFF 符号解析 + ImageBase
        └── dwarf_lines.c   PE 内嵌 DWARF 行号（可选）
src/inject_common.c        公共层：注入桩生成与编排（平台无关）
src/var_eval.c             公共层：DWARF 表达式求值 + CFA 解释
tools/vm/                  裸机验证（QEMU + Multiboot，不依赖 Windows 镜像）
tests/
├── run_tests.sh           Linux 端到端测试
├── run_pe_dwarf_test.sh   PE DWARF 变量解码验证
└── pe_dwarf_harness.c     PE DWARF harness
.github/workflows/ci.yml     GitHub Actions CI（四平台验证线）
```

两套后端实现同一份 `veridoc.h` 接口，公共层无需感知平台差异。

### 平台能力对照

| 能力 | Linux | Termux | Windows |
|---|---|---|---|
| 断点 / 继续 | ✓ | ✓ | ✓ |
| 源码级单步（`step` / `next`） | ✓ (DWARF) | ✓ (有行号时) | ✓ (有行号时) |
| 指令级单步（`stepi` / `nexti`） | ✓ | ✓ | ✓ |
| 一次性断点 / until 跳出循环 | ✓ | ✓ | ✓ |
| 条件断点（`if <表达式>`） | ✓ | ✓ | ✓ |
| 监视点（DR0-DR3 数据断点） | ✓ (x86) | ✓ (ARM 需适配) | ✓ (x86) |
| 信号捕获（崩溃现场调试） | ✓ | ✓ | ✓ (异常码映射) |
| 信号语义（处理器照常执行 / 默认动作可观察） | ✓ | ✓ | ✓ (异常码) |
| 附加到运行中的进程 / 解除附加 | ✓ | ✓ | ✓ (SeDebugPrivilege) |
| 执行路径记录到文件（trace） | ✓ | ✓ | ✓ |
| 全局变量读写（局部 → DWARF 全局 → 符号表） | ✓ | ✓ | ✓ |
| 非 PIE（`-no-pie`）可执行文件 | ✓ | ✓ | — |
| 多线程（线程表 / 切换 / all-stop） | ✓ | ✓ | ✓ (列表与切换) |
| 寄存器 / 内存查看 / 反汇编 | ✓ | ✓ | ✓ |
| 源码查看（`list`） | ✓ | ✓ | ✓ |
| C 表达式求值 (`print`) | ✓ | ✓ | ✓ |
| 符号名解析 | ✓ (ELF) | ✓ (ELF) | ✓ (PE) |
| 源码行号 | ✓ (DWARF) | 可选 | ✓ (PE 内嵌 DWARF，需 libdwarf) |
| 局部变量求值 | ✓ (DWARF) | 可选 | ✓ (PE 内嵌 DWARF，需 libdwarf) |
| 复合类型/数组元素展开 | ✓ (DWARF) | 可选 | ✓ (PE 内嵌 DWARF，需 libdwarf) |
| STL 容器 (`std::vector`) | ✓ (DWARF) | 可选 | ✓ (PE 内嵌 DWARF，需 libdwarf) |
| STL 字符串 (`std::string`) | ✓ (DWARF，含 SSO) | 可选 | ✓ (PE 内嵌 DWARF，需 libdwarf) |
| STL 关联容器 (`std::map`) | ✓ (DWARF，红黑树) | 可选 | ✓ (PE 内嵌 DWARF，需 libdwarf) |
| 位域 (bitfield) | ✓ (DWARF bit_size/offset) | 可选 | ✓ (PE 内嵌 DWARF，需 libdwarf) |
| 命令行补全 | ✓ (readline) | ✓ | ✗ (fgets) |

> Windows 的源码行号与局部变量求值需在 MSYS2/MinGW 安装 libdwarf 并用 `-DVD_WINDOWS_DWARF=ON` 构建；MinGW 编译时加 `-g` 即可把 DWARF 段嵌入 PE。MSVC 的 PDB 调试信息暂不支持。地址统一按 64 位处理，兼容 Windows LLP64。

## 许可证

MIT
