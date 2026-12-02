# Veridoc 用户手册

> 版本 0.2.2 · 最终归档版<br>
> 本文覆盖**全部交互命令**、表达式语义、输出解读、典型工作流与排错。  
> 想读源码实现请转 [ARCHITECTURE.md](ARCHITECTURE.md)；想看实战对照请转 [DEBUGGING_EXPERIENCE.md](DEBUGGING_EXPERIENCE.md)。

---

## 1. 这份手册适合谁

Veridoc 是一个**原生调试器**，不是 gdb 的前端，也不解析任何外部调试器的输出。它更适合下面这些人：

- 学编译型语言（C / C++），想在“看得见的源码行”上理解调用栈、局部变量和内存；
- 希望调试器能**在目标进程里执行一段代码或函数**，以便复现某个只在真实进程状态下才出现的问题；
- Windows 用户，想利用调试权限做 attach、改值、DLL 注入；
- 极客：想完全掌握调试器的每一条命令、每段桩代码和每份文档，而不是接受一个黑盒工具。

它**不适合**作为 gdb 的全量替代品。真实差距和边界见 [FAQ_AND_LIMITATIONS.md](FAQ_AND_LIMITATIONS.md)。

---

## 2. 环境与通用约定

### 2.1 被调试程序怎么编译

| 目标 | 建议 | 原因 |
|---|---|---|
| 本地 C/C++ 学习 | `gcc -g -O0` / `g++ -g -O0` | DWARF 行号、局部变量、结构体/STL 信息完整；`-O0` 避免变量被优化掉 |
| 不带调试信息 | 仍可断点、反汇编、符号名、全局变量（符号表） | 没有行号与局部变量 |
| Windows MinGW | `x86_64-w64-mingw32-gcc -g -O0`，并给 Veridoc 开 `-DVD_WINDOWS_DWARF=ON` | DWARF 内嵌在 PE 中 |
| MSVC | 暂不支持 PDB | 仅 PE 符号表可用 |

### 2.2 交互式提示符

```
veridoc> 
```

- 支持 Tab 补全（有 readline 时）与上下箭头历史。
- Windows / 精简构建用 `fgets`，没有 Tab 补全与历史。
- 命令区分大小写；别名见 §10。
- `#` **不是** shell 注释；在交互命令行里请输入有效命令。脚本文件中的注释才用 `#`（见 §5.3）。

### 2.3 位置（location）的写法

以下写法在 `break`、`tbreak`、`jump`、`until`、`list` 中通用（具体命令支持的子集见各节）：

| 写法 | 例子 | 含义 |
|---|---|---|
| 函数名 | `factorial`、`Circle::area()` | 走符号表；C++ 会同时匹配反修饰名 |
| `文件:行号` | `demo.c:8` | 走 DWARF 行号表 |
| 十六进制地址 | `0x4011a0` | 直接给运行时地址 |
| 符号+偏移 | `main+8`（仅地址表达式命令） | 符号相对地址 + 加载基址 + 偏移 |
| 寄存器±偏移 | `$rbp-16`（仅地址表达式命令） | 寄存器值 ± 偏移 |

> 注意：PIE / ASLR 下，符号表和 DWARF 给出的是**相对地址**。Veridoc 会自动加 `vd_load_base()`；自己手算地址时别忘了这一层。

---

## 3. 五分钟上手：一次完整会话

先构建并编译示例（细节见 [BUILD_AND_CI.md](BUILD_AND_CI.md)）：

```bash
cmake -S . -B build && cmake --build build -j4
gcc -g -O0 -o examples/demo examples/demo.c
./build/veridoc examples/demo
```

一次带讲解的会话：

```
veridoc> break factorial
断点已设置: factorial
veridoc> run
程序已启动
函数: factorial, 文件: demo.c, 行号: 5
=>   5    if (n <= 1) return 1;
veridoc> print n
4
veridoc> info locals
n = 4
veridoc> set n = 1
veridoc> print n
1
veridoc> continue
函数: main, 文件: demo.c, 行号: 12
=>  12    printf("result=%d\n", r);
veridoc> backtrace
#0  main  at demo.c:12
#1  __libc_start_main  at ??:0
veridoc> quit
```

这 8 条命令覆盖了调试器的核心循环：**设断点 → 启动 → 看位置 → 查/改变量 → 继续 → 看调用栈 → 退出**。

每次停下时，Veridoc 会先打印一行位置摘要（`函数 at 文件:行号`），并尽量直接显示当前源码行，`=>` 标记当前执行行。这样你不必每条命令都手动敲 `where` 和 `list`。

---

## 4. 命令语法通则

### 4.1 命令与参数

```
命令 [参数...]
```

- 命令名与参数用第一个空格分隔，其余空格保留给参数本身。
- `x` 是特例：地址表达式里的空格属于表达式，末尾纯数字才作为字节数（见 §5.23）。
- `info` 是子命令族：`info break|locals|watch|catch|threads|frame|registers`。
- 错误用法会打印一行“用法: ...”，不会破坏当前调试状态。

### 4.2 别名

| 全称 | 别名 |
|---|---|
| `break` | `b` |
| `tbreak` | `tb` |
| `until` | `u` |
| `continue` | `c` |
| `step` | `s` |
| `next` | `n` |
| `stepi` | `si` |
| `nexti` | `ni` |
| `jump` | `j` |
| `backtrace` | `bt` |
| `list` | `l` |
| `print` | `p` |
| `thread` | `th` |
| `condition` | `cond` |
| `enable` | `en` |
| `disable` | `dis` |
| `source` | `src` |
| `help` | `h` |
| `quit` | `q` |
| `regs` | `info registers` / `info reg` |

### 4.3 状态前提

| 命令组 | 前提 |
|---|---|
| `break` / `watch` / `catch` / `condition` / `ignore` / `enable` / `disable` | 已 `load`（`break` 可在 `run` 前设置） |
| `continue` / `step*` / `finish` / `until` / `jump` | 目标已启动且处于停止状态 |
| `print` / `set` / `x` / `disasm` / `info locals` / `display` | 目标已启动；局部变量还需 DWARF |
| `inject` / `debug` | 目标已启动（一般 attach 到一个活着的目标） |
| `detach` | 通过 `attach` 接入的目标 |

---

## 5. 命令详解

### 5.1 `trace`

**用法**

```
trace on [文件]
trace off
trace
```

**语义**  
开启后，每一次停止事件都会向文件写一行，并立即 `flush`。记录字段依次为：

```
序号  相对时间(ms)  线程号  事件  指令地址  函数 at 文件:行号  [signal=名称(编号)]
```

事件包括 `run`、`continue`、`step`、`next`、`stepi`、`nexti`、`finish`、`attach`、`signal`、`stop`、`quit`。省略文件名时写入 `veridoc-trace.log`。

**例子**

```
veridoc> trace on run.log
开始记录进程行为
veridoc> run
veridoc> continue
veridoc> trace off
已停止记录
```

输出片段：

```
000001      0.142 1      run       0x0000000000401149 main at demo.c:10
000002    128.704 1      continue  0x0000000000401129 factorial at demo.c:5
```

**要点**

- 每行立即落盘，目标崩溃也不会丢最后几条。
- `trace` 记录“程序走过哪里”，`source` 记录“你敲了什么”，两者配合才能完整复现一次调试。

---

### 5.2 `attach` / `detach`

**用法**

```
attach <pid>
detach
```

**语义**  
`attach` 接管一个已经在运行的进程：

1. 先从 `/proc/<pid>/exe`（Linux）或 `QueryFullProcessImageName`（Windows）取映像路径；
2. 按路径加载符号、DWARF、行号；
3. 再挂上调试器。

因此 attach 之后同样能 `where`、`list`、`print counter`、`set counter = 4242`。

`detach` 会先把所有软件断点的原始字节写回，再放手。不写回的话，目标继续运行到 0xCC 会崩溃。

**例子**

```
veridoc> attach 12345
已附加到进程 12345
veridoc> where
函数: tick, 文件: globals_demo.c, 行号: 18
veridoc> p counter
7
veridoc> set counter = 4242
veridoc> detach
已解除附加，进程继续运行
```

**权限与边界**

- Linux：受 `kernel.yama.ptrace_scope` 限制，CI 里会尝试设为 0；只能 attach 有权限的进程。
- Windows：需要管理员权限启用 `SeDebugPrivilege`；PPL（如 `lsass`）即使管理员也无法附加。
- `quit` 对从 `run` 启动的目标会终止它；对 `attach` 接入的目标只执行 detach，不杀进程。

---

### 5.3 `source`

**用法**

```
source <脚本文件>
```

**语义**  
逐行执行预先写好的命令，执行前回显。空行与 `#` 开头的行跳过；脚本里的 `quit` 只结束脚本，不退出调试器。

**例子**

`repro.vd`：

```
# 复现 counter 被改坏的路径
break tick
run
continue
p counter
set counter = 1
continue
```

```
veridoc> source repro.vd
```

**要点**

- 脚本里的每行等价于手工输入，因此所有命令的注意事项同样适用。
- 与 `trace` 搭配：一次给出“程序路径 + 调试操作”的完整复现包。

---

### 5.4 断点属性：`condition` / `ignore` / `enable` / `disable`

#### `condition`

```
condition <断点编号> [表达式]
cond <断点编号> [表达式]
```

给已存在的断点换条件；省略表达式即清除条件，恢复为无条件断点。条件在当前帧用实时寄存器求值，可引用局部变量、全局变量与寄存器。

```
veridoc> condition 2 i == 5
veridoc> condition 2        # 清除条件
```

#### `ignore`

```
ignore <断点编号> <次数>
```

接下来 N 次命中**静默跳过**：不打印、不求条件；第 N+1 次才真正停下。`0` 表示取消忽略。

```
veridoc> ignore 1 100       # 直接看第 101 次迭代
```

> 实现上 `ignore` 先于 `condition` 判断。两者同时设置时，`ignore` 期间不会浪费时间求条件，也不会把条件结果误报给用户。

#### `enable` / `disable`

```
enable <编号...|all>
disable <编号...|all>
```

`disable` 把原始指令字节写回，程序不再停下，但断点定义、条件、忽略次数全部保留；`enable` 再把 0xCC 写回。

```
veridoc> disable 1
veridoc> disable all
veridoc> enable 2 3
veridoc> enable all
```

**为什么不用 `delete` 代替 `disable`**：`delete` 会丢掉条件与 ignore 计数，重新设置还得再敲一遍；`disable` 适合“先跳过这段，待会还回来”。

**内部不变量**：未被 `enable` 写入过的断点不会被恢复字节；被 `disable` 的断点不会被重新插入。这一点在多线程 all-stop 下尤其重要。

---

### 5.5 `load`

```
load <可执行文件>
```

解析 ELF（符号表 + DWARF）或 PE（导出/COFF 符号 + 可选内嵌 DWARF）。命令行直接带可执行文件路径时会自动执行 `load`。

```
veridoc> load ./examples/demo
已加载: ./examples/demo
```

重新 `load` 会清理上一轮的线程表、断点、符号与行号缓存，避免编号错乱。

---

### 5.6 `run`

```
run [参数...]
```

以 `fork + PTRACE_TRACEME`（POSIX）或 `CreateProcess(DEBUG_PROCESS)`（Windows）启动目标，停在执行入口前，并恢复先前设置的断点字节。

```
veridoc> run alpha --verbose
程序已启动
```

- 参数按空格切分，不需要自己写 `argv[0]`。
- 若目标很快退出，`continue` 会报告退出状态并结束会话。

---

### 5.7 `break` / `tbreak`

```
break <函数名|0x地址|文件:行号> [if <条件>]
tbreak <函数名|0x地址|文件:行号>
```

`break` 插入 INT3（0xCC）软件断点；命中时恢复原字节并把指令指针回退。`tbreak` 是“一次性断点”，命中后立即删除。

**三种定位方式**

```
veridoc> break factorial
veridoc> break demo.c:8
veridoc> break 0x4011a0
veridoc> tbreak main
```

**条件断点**

```
veridoc> break demo.c:8 if n > 3 && n % 2 == 0
veridoc> break tick if counter == 100 && table[2] > 0
```

条件不成立时，Veridoc 会单步越过该指令、重新插入断点并继续运行，不会打扰你。

**C++ 与 prologue**

`break Circle::area()` 会先查符号表，不会把 `::` 误判成 `文件:行号`。函数断点会跳过 prologue，停在函数体第一行——这与 gdb 默认行为一致，否则 `print n` 会读到未初始化的栈垃圾。

---

### 5.8 `until`

```
until [行号|文件:行号|函数名]
```

不带参数时：在当前函数内运行到**行号大于当前行**的下一条语句，一步跳出循环。若当前已是函数最后一行，等价于 `finish`。带参数时运行到指定位置（内部用一次性断点）。

```
veridoc> until            # 跳出当前 for/while
veridoc> until demo.c:30  # 直接跑到第 30 行
```

循环首行如果本身有断点，`until` 会自动跳过它的重复命中，避免“还没出循环就又停下”。

---

### 5.9 `watch` / `rwatch` / `awatch`

```
watch <变量|表达式>
rwatch <变量|表达式>
awatch <变量|表达式>
```

基于 x86 调试寄存器 DR0–DR3 的硬件数据断点：

| 命令 | 触发 |
|---|---|
| `watch` | 写入 |
| `rwatch` | 读取（x86 限制：实际按读写触发） |
| `awatch` | 读写 |

表达式语法与 `print` 一致：`n`、`p.x`、`arr[i]`、`v[i]` 等。最多 4 个；位于寄存器中的变量没有内存地址，不能监视。

```
veridoc> watch total
veridoc> watch nums[2]
veridoc> info watch
veridoc> delete watch 1
```

命中时 Veridoc 读 DR6 判断哪个寄存器触发，并累加对应监视点的命中次数。

---

### 5.10 `info` 子命令总览

```
info break        # 断点：编号、地址、位置、命中次数、条件、启用状态
info watch        # 监视点：编号、地址、宽度、类型、表达式、命中次数、DR
info catch        # 捕获点：编号、信号名、编号、命中次数
info threads      # 线程：编号、系统 TID、状态、当前位置，* 为焦点
info frame        # 当前帧：返回地址、rbp、rsp、源码位置
info locals       # 当前帧全部局部变量/参数
info registers    # 同 regs
```

`info break` 里“禁用”表示断点定义仍在但未写 0xCC；“一次性”表示 `tbreak` / `until` 用的临时断点。

---

### 5.11 `continue`

```
continue
c
```

继续执行到下一个断点、监视点、捕获信号或程序结束。若当前停在断点处，会先单步越过原指令再继续，避免重复命中。

**信号语义（重点）**

- 进程收到信号时，调试器**先看到一次停止**并报告位置；
- `continue` 时把信号交还给程序：
  - 装了处理器的信号（`raise(SIGALRM)`、`SIGUSR1`…）由内核重新投递，处理器照常运行；
  - 没有处理器的信号（`SIGSEGV`）按默认动作终止进程。

因此崩溃现场要先 `backtrace` / `print` 看清，再决定是否继续。

---

### 5.12 `step` / `next`

```
step
next
```

| 命令 | 语义 |
|---|---|
| `step` | 源码级单步**进入**：执行到下一行；这一行有函数调用就进入被调函数 |
| `next` | 源码级单步**跳过**：执行到下一行；函数调用整体跳过 |

实现方式是“重复指令级单步直到 DWARF 行号变化”，与 gdb 语义一致。没有行号信息时自动退化为单条指令。

```
veridoc> step        # 进 factorial
veridoc> next        # 只走当前行，不进 printf
```

---

### 5.13 `stepi` / `nexti`

```
stepi
nexti
```

| 命令 | 语义 |
|---|---|
| `stepi` | 一条机器指令后停下，不受源码行影响 |
| `nexti` | 一条机器指令；若当前是 `call`，运行到返回处，不进入被调函数 |

适合与 `disasm` 配合做汇编级调试：

```
veridoc> disasm 32
veridoc> stepi
veridoc> regs
```

---

### 5.14 `finish`

```
finish
```

在当前函数返回地址放临时断点并继续，停在函数返回之后。配合 `frame` / `up` 可以逐层“走回去”。

---

### 5.15 `delete`

```
delete <编号>
delete watch <编号>
delete catch <编号>
```

按 `info break` / `info watch` / `info catch` 的编号删除。删除断点时会恢复目标地址处的原始指令字节。

```
veridoc> delete 1
veridoc> delete watch 2
veridoc> delete catch 1
```

---

### 5.16 `thread` / `info threads`

```
info threads
thread <编号>
```

`info threads` 列出全部线程：编号、系统 TID、状态、当前位置；`*` 标记焦点线程。`thread <N>` 切换焦点后，`print` / `backtrace` / `list` 都作用于新线程。

POSIX 端用 `PTRACE_O_TRACECLONE` 跟踪 clone 出的新线程；断点命中时 all-stop 冻结其余线程，避免恢复断点字节的窗口期内别的线程漏过同一断点。

```
veridoc> info threads
  *1  tid=23411  stopped  main at demo.c:12
   2  tid=23412  stopped  worker at jobs.c:40
veridoc> thread 2
veridoc> bt
```

---

### 5.17 `jump`

```
jump <函数名|文件:行号|0x地址>
j <...>
```

改写当前线程的 `rip`，让执行流从新位置继续。**只改 rip**，不改栈和其他寄存器。

```
veridoc> set flag = 0
veridoc> jump demo.c:42     # 回到分支点重跑
```

**安全建议**：同一函数内往回跳最安全。跨函数跳转时，栈帧、局部变量和返回地址必须自洽，否则很容易崩溃——这正是“可复现”的代价。

---

### 5.18 `catch` / `info catch`

```
catch <信号名|编号>
info catch
```

在被调试进程收到指定信号时停下，并计入命中次数。信号名大小写不敏感，可省略 `SIG` 前缀：`catch SIGSEGV`、`catch segv`、`catch 11` 等价。

常见信号：`SIGSEGV(11)` 非法内存访问、`SIGFPE(8)` 算术异常、`SIGABRT(6)` 异常终止。`SIGTRAP` 由断点机制专用，不可捕获。

```
veridoc> catch SIGSEGV
veridoc> run
veridoc> backtrace
veridoc> print p
```

**注意**：即使没有设置捕获点，非 `SIGTRAP` 信号也会先让程序停下并报告位置；只是不会计入 `info catch` 的命中次数。Windows 侧把异常码映射到统一信号编号。

---

### 5.19 `backtrace` / `frame` / `up` / `down`

```
backtrace
bt
frame [编号]
up
down
```

- `backtrace` 基于帧指针链回溯，显示层级、地址、函数名与源码位置；`=>` 标记当前帧。
- `frame N` 选择第 N 帧（0 = 栈顶）；不带参数只显示当前编号。
- `up` 向调用者方向移动一层；`down` 向被调用者方向移动一层。

```
veridoc> bt
=>#0  factorial  at demo.c:5
  #1  main      at demo.c:12
veridoc> up
veridoc> print n
```

`print`、`info locals`、`set` 都按当前帧上下文求值。切到上层帧后，`n` 是调用者的 `n`，不是被调函数的。

---

### 5.20 `regs` / `info registers` / `disasm`

```
regs
info registers
info reg
disasm [字节数]
```

`regs` 显示 x86-64 通用寄存器（十六进制），包含 `rip`/`rsp`/`rbp`/`fs_base` 等。`disasm` 从当前 `rip` 开始用 Capstone 反汇编，默认 32 字节。

```
veridoc> regs
veridoc> disasm 48
```

寄存器在 `print` 和 `x` 里也能直接用：`p rax`、`p $rax`、`x $rsp+16 32`。

---

### 5.21 `list` / `where`

```
list [行号|文件:行号|函数名|+|-]
where
```

`where` 只给当前位置（地址、函数、文件、行号）。`list` 以当前行为中心显示上下各 5 行，`=>` 标记当前行；`+` / `-` 翻页。

```
veridoc> where
函数: factorial, 文件: demo.c, 行号: 5
veridoc> list
=>  5    if (n <= 1) return 1;
    6    return n * factorial(n - 1);
veridoc> list 20
veridoc> list demo.c:30
veridoc> list main
veridoc> list +
```

多目录工程的相对路径会按 `DW_AT_comp_dir` 补全；仍不可读时按“文件名 + 公共父目录”在行号表里反查。

---

### 5.22 `print`

```
print <表达式>
p <表达式>
```

`print` 支持四类表达式：

1. **字面量**：十六进制、十进制、浮点；
2. **寄存器**：`rax`、`$rax`、`rsp`、`rip` 等（统一输出 hex + 十进制）；
3. **变量与路径**：局部变量、参数、全局变量、结构体/类成员、数组元素、STL 容器与字符串、位域；
4. **函数/符号地址**：`print factorial` 给出地址。

**完整表达式示例**

```
veridoc> p n * 2 + 1
veridoc> p i == 3 && counter > 0
veridoc> p rax + 1
veridoc> p p
{x = 3, y = 7}
veridoc> p line.a.y
2
veridoc> p ptr->field
9
veridoc> p this->value_
13
veridoc> p nums[2]
30
veridoc> p v
[10, 20, 30]
veridoc> p v[1]
20
veridoc> p s
"hello"
veridoc> p s[1]
'e'
veridoc> p m
{1 => "one", 2 => "two"}
veridoc> p f.d
3.5
```

**细节见 §6**。局部变量需要 `-g`；没有 DWARF 时仍可求寄存器、字面量与符号地址。

---

### 5.23 `x`

```
x <地址表达式> [字节数]
```

以十六进制 + ASCII 每行 16 字节转储进程内存。字节数默认 64，范围 1–4096。

**地址表达式支持**：

- `0x` 十六进制 / 十进制；
- 寄存器名（可带 `$`）；
- 符号名（自动加加载基址）；
- `+` / `-` 偏移，允许空格。

```
veridoc> x rsp 64
veridoc> x $rbp-16 32
veridoc> x main+8 16
veridoc> x 0x7ffd1234 32
```

**解析规则**：先整体当表达式解析；整体失败时，才把最后一个空白后的纯数字当作字节数。因此 `x $rbp - 16 16` 和 `x $rbp-16 16` 都能正确工作。

---

### 5.24 `set`

```
set <变量> = <值>
```

在当前帧按 DWARF location 写回进程内存。值支持十进制、`0x` 十六进制、负数与浮点（IEEE-754）。

```
veridoc> set n = 10
veridoc> set result = 0x2a
veridoc> set x = -3.5
veridoc> set p.x = 42
veridoc> set ptr->field = 9
veridoc> set this->value_ = 9
veridoc> set nums[2] = 99
veridoc> set v[1] = 99
veridoc> set s[0] = 72
veridoc> set bits.flag = 1
```

位域写入采用**读-改-写**，只影响目标位，不动相邻位。位于寄存器中的标量变量暂不支持写入。

---

### 5.25 `display` / `undisplay`

```
display [表达式]
undisplay <编号|all>
```

`display` 把表达式加入自动显示列表；之后每次程序停下都会自动 `print` 一次。不带参数时列出当前项。

```
veridoc> display n
1: n
veridoc> display counter + 1
2: counter + 1
veridoc> continue
自动显示 1: n = 4
自动显示 2: counter + 1 = 8
veridoc> undisplay 1
veridoc> undisplay all
```

适合盯着循环里的几个关键变量，不用每次停下都手敲。

---

### 5.26 `debug`

```
debug <函数名|0x地址> [整数参数 ...]
```

让**目标进程自己执行一次**指定函数并取回返回值，最多 4 个整数参数（支持 `0x` 前缀）。

```
veridoc> debug factorial 5
函数 factorial 返回: 120
veridoc> debug 0x4011a0 1 2 3
```

**实现要点**：在目标里申请可执行页，写一段调用桩，临时把 `rip`/`rsp` 指过去；桩尾 `int3` 停回调试器后读回 `rax`，再完整还原寄存器与栈。

- Linux/SysV：参数走 `rdi/rsi/rdx/rcx`；
- Windows/Win64：参数走 `rcx/rdx/r8/r9`，并预留 32 字节影子空间；
- 只有真正撞到 `int3`（信号 5）才算成功；函数崩溃会把调试器带到崩溃现场。

这就是“调试器执行对应命令/代码以便复现”的落点。

---

### 5.27 `inject`

```
inject <DLL 或 .so 的绝对路径>
```

把动态库塞进正在调试的进程，返回模块加载基址。

```
veridoc> inject C:\tools\hook.dll
已注入 hook.dll，加载基址 0x00007ffb12340000
veridoc> inject /tmp/libhook.so
已注入 libhook.so，加载基址 0x00007f12ab340000
veridoc> continue
```

**实现要点**：

- Windows：`VirtualAllocEx` + `LoadLibraryW`，路径转 UTF-16；不创建远程线程。
- POSIX：远程发起一次 `mmap` 取 RWX 页 + `dlopen`，路径按 UTF-8 原样写入。
- 借当前线程执行桩，`int3` 停回后读回模块句柄，恢复全部寄存器/栈。
- 注入后现场干净，可以 `continue` / `step`。

**排错环境变量**

| 变量 | 作用 |
|---|---|
| `VD_INJECT_TRACE=1` | 打印注入块地址、桩地址、栈顶、装载函数地址、`fs_base`；失败时打印崩溃现场 `rip`/`rsp`/`rbp` 与栈顶 |
| `VD_INJECT_DEBUG=1` | 打印 `dlopen` 落在哪个库、本进程与目标进程基址、算出的偏移 |

```bash
VD_INJECT_TRACE=1 VD_INJECT_DEBUG=1 veridoc
```

排查顺序：先看装载函数地址是否落在目标某个 `r-x` 段内（不对就是基址算错），再看崩溃 `rip` 是否落在映像之外（多半跳到了坏指针）。Windows 侧细节与已知边界见 [WINDOWS_INJECTION.md](WINDOWS_INJECTION.md)。

---

### 5.28 `help` / `quit`

```
help [命令]
h [命令]
quit
q
```

`help` 不带参数列出所有命令；带命令名显示该命令的用法、说明与示例。`quit` 退出：

- 从 `run` 启动的目标：终止进程；
- 从 `attach` 接入的目标：自动 `detach`，进程继续独立运行。

---

## 6. 表达式与变量系统

### 6.1 表达式文法

C 风格子集，优先级从低到高：

| 优先级 | 运算符 |
|---|---|
| 最低 | `\|\|` |
|  | `&&` |
|  | `==` `!=` |
|  | `<` `>` `<=` `>=` |
|  | `+` `-` |
|  | `*` `/` `%` |
| 最高 | `!` 一元 `-` 一元 `+`、括号 |

- 支持整数字面量与浮点字面量。
- `%` 会先把操作数转成 `long long` 再取模。
- 内部用 `double` 承载，**超过 2^53 的整数会丢精度**；极大地址请用 `x` / 寄存器，不要放进算术表达式。
- `$reg` 中的 `$` 只对寄存器有效；写错寄存器名会直接报错，不会退化成变量查找。

### 6.2 寄存器操作数

`print rax` 与 `print $rax` 等价，都会输出 `0x... (十进制)`。`x`、`jump` 的地址表达式也接受 `$rbp-16` 这类写法。

### 6.3 变量查找链

一次变量解析按以下顺序：

1. **当前帧局部变量 / 参数**（DWARF location + CFI）；
2. **DWARF 全局变量**（挂在伪作用域 `<globals>` 下）；
3. **符号表**（让没有 `-g` 的程序也能读全局）。

同名时局部优先，符合 C 的作用域规则。这条链被 `print`、条件断点、监视点、`display` 共用，因此：

```
p counter
p counter + 1
p table[3]
break tick if counter == 100
watch table[2]
```

里的 `counter` / `table` 都能解析，不是只有裸写 `p counter` 才行。

### 6.4 复合类型

| 类型 | 显示 | 路径 |
|---|---|---|
| 结构体/类 | `{x = 3, y = 7}` | `obj.field`、`obj.sub.field`、`ptr->field`、`this->field` |
| 数组 | `[10, 20, 30]` | `arr[i]`、`p[i]`、`obj.arr[i].field` |
| `std::vector<T>` | `[10, 20, 30]` | `v[i]`、`v[i].field`；元素可为整数/浮点/结构体/字符串 |
| `std::string` | `"text"` | `s[i]`；自动区分 SSO 与堆分配 |
| `std::map<K,V>` | `{k1 => v1, k2 => v2}` | 中序遍历红黑树，键有序 |
| 位域 | 按底层整数显示 | `bits.flag`；写入用读-改-写 |

继承基类偏移按 DWARF 累加；STL 解析纯 DWARF + 内存读取，**不执行被调试进程代码**。

### 6.5 值从哪里来

- DWARF location 是一串操作码：`fbreg`、`bregN`、`addr`、`call_frame_cfa`、`deref`、`plus`、`stack_value` 等。
- `fbreg` / `call_frame_cfa` 依赖 CFI 计算出的 CFA，所以函数 prologue 之前读局部变量会得到垃圾值——gdb 也一样。
- 变量可以是“内存地址”或“直接在栈顶的值”（`stack_value`）。Veridoc 按 `DW_AT_encoding` 格式化为有符号数、无符号数、浮点或指针。

---

## 7. 输出解读

### 7.1 停止信息

```
函数: factorial, 文件: demo.c, 行号: 5
=>   5    if (n <= 1) return 1;
```

- `=>` 是当前执行行；源码行号来自 DWARF。
- 没有 DWARF 时只显示地址与函数名，不显示源码。
- 停在信号现场时，位置后没有 `=>`，请用 `where` / `bt` 确认。

### 7.2 断点 / 监视点命中

```
断点 1 命中: factorial at demo.c:5
监视点 1 命中: total
```

命中次数在 `info break` / `info watch` 中累计；`ignore` 期间的命中不打印，但仍会计入 `hit_count`。

### 7.3 信号停止

```
进程收到信号 SIGSEGV(11)，地址 0x0000000000401189
```

这是“第一次到达调试器”的报告。此时不要急着 `continue`；先看 `bt`、`where`、`print`。

### 7.4 内存转储

```
0x00007ffd1234: 48 89 05 11 22 33 44 00  ...H..."3D..
```

每行 16 字节：左侧地址，中间十六进制，右侧 ASCII（不可打印字符显示为 `.`）。

### 7.5 反汇编

```
0x0000000000401129: push   rbp
0x000000000040112a: mov    rbp, rsp
```

Capstone 统一输出，三平台一致；字节序列来自目标进程当前 `rip` 附近。

---

## 8. 典型工作流

### 8.1 循环里第 N 次才出问题

```
break tick
run
ignore 1 99
continue
p counter
```

若条件还依赖变量，再加 `condition 1 counter == 100`。`ignore` 先于条件，前 99 次连条件都不求。

### 8.2 谁改坏了这个变量

```
watch total
continue
backtrace
```

监视点命中时停在写指令之后，直接 `bt` 找调用者。最多 4 个硬件槽位。

### 8.3 崩溃现场

```
catch SIGSEGV
run
bt
where
p p->field
x rsp 64
```

看清现场后再决定是否 `continue`（继续会按默认动作终止进程）。

### 8.4 复现一次问题

```
trace on bug.log
source repro.vd
trace off
```

`bug.log` 给出程序路径，`repro.vd` 给出调试操作，二者是一份可交付的复现包。

### 8.5 在活进程上做实验

```
attach <pid>
p counter
set counter = 4242
debug helper 1 2 3
inject /path/to/hook.so
detach
```

`debug` 与 `inject` 都会恢复现场，detach 后目标继续跑原来的逻辑。

### 8.6 重跑一段代码

```
break branch_point
run
set flag = 0
jump branch_point
continue
```

只改 `rip`，不改栈；同函数内回跳最安全。

### 8.7 学 C++ / STL

```
break Circle::area()
run
p this->value_
p v
p v[1].weight
p s
p m
```

C++ 名称会自动反修饰；`std::vector` / `std::string` / `std::map` 由 DWARF 直接解码，不依赖 libstdc++ 运行时。

---

## 9. 故障排查

| 现象 | 常见原因 | 处理 |
|---|---|---|
| 断点显示“符号未找到” | 目标 strip 过或没有符号表 | 用 `文件:行号`（需 `-g`）或绝对地址 |
| `where` 没有源码行 | 编译时没 `-g`，或源文件被移走 | 重新 `gcc -g -O0`；源码放回原路径 |
| 函数断点一进去变量是垃圾 | 停在 prologue 之前 | 继续 `next` 一行；这是 DWARF 语义限制，gdb 也一样 |
| 断点没命中 | 断点被 `disable`，或 `ignore` 还在计数 | `info break` 查看状态与条件 |
| PIE 地址算错 | 手写地址没加加载基址 | 用符号名 / `文件:行号` 定位；`x`/`jump` 用 `main+8` |
| attach 失败 | ptrace_scope / 权限 / PPL | Linux 调 `ptrace_scope`；Windows 用管理员 |
| `inject` 返回 0 | 路径不存在、位数不匹配、依赖缺失、基址算错 | 开 `VD_INJECT_DEBUG=1` / `VD_INJECT_TRACE=1` |
| 注入后崩溃在 libc 外 | 远程 `mmap` 失败或栈压穿 | 检查 `rip` 是否落在映像外；已使用 1MB 参数块规避 |
| 表达式求值失败 | 变量不在当前帧，或用了未支持运算符 | `frame` / `up` 切到正确帧；简化表达式 |

---

## 10. 命令速查表

| 命令 | 别名 | 一句话 |
|---|---|---|
| `load` | | 加载可执行文件与符号/DWARF |
| `run` | | 启动目标 |
| `trace` | | 记录执行路径到文件 |
| `source` | `src` | 重放命令脚本 |
| `attach` | | 接管已运行进程 |
| `detach` | | 放手，写回断点字节 |
| `break` | `b` | 设置断点（可带 `if`） |
| `tbreak` | `tb` | 一次性断点 |
| `condition` | `cond` | 改/清断点条件 |
| `ignore` | | 跳过前 N 次命中 |
| `enable` / `disable` | `en` / `dis` | 启用/禁用但保留定义 |
| `until` | `u` | 跳出循环 / 运行到指定行 |
| `watch` / `rwatch` / `awatch` | | 硬件数据断点 |
| `catch` | | 捕获信号 |
| `continue` | `c` | 继续运行 |
| `step` / `next` | `s` / `n` | 源码级单步进入/跳过 |
| `stepi` / `nexti` | `si` / `ni` | 指令级单步进入/跳过 |
| `finish` | | 运行到函数返回 |
| `jump` | `j` | 改写 PC（不重启） |
| `backtrace` | `bt` | 调用栈 |
| `frame` / `up` / `down` | | 选择/移动当前帧 |
| `regs` | `info registers` | 寄存器 |
| `disasm` | | 反汇编 |
| `list` | `l` | 查看源码 |
| `where` | | 当前位置 |
| `print` | `p` | 表达式求值 |
| `x` | | 内存转储 |
| `set` | | 写变量 |
| `display` / `undisplay` | | 自动显示表达式 |
| `debug` | | 在目标里调用函数 |
| `inject` | | 注入 DLL / .so |
| `info break/watch/catch/threads/frame/locals` | | 各类信息 |
| `delete` | | 删除断点/监视点/捕获点 |
| `thread` | `th` | 切换焦点线程 |
| `help` | `h` | 内建文档 |
| `quit` | `q` | 退出（attach 目标只 detach） |

---

**下一步**：想理解这些命令背后怎么实现，读 [ARCHITECTURE.md](ARCHITECTURE.md)。
