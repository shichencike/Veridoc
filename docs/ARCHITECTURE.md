# Veridoc 架构设计

> 版本 0.2.2 · 最终归档版<br>
> 本文解释“命令是怎么落到进程内存里的”。配合 [USER_MANUAL.md](USER_MANUAL.md) 阅读效果最好。

---

## 1. 设计目标与约束

Veridoc 的设计从一开始就不是“再做一份 gdb”，而是几条明确的工程约束：

1. **原生实现**：POSIX 用 `ptrace`，Windows 用 Win32 Debug API。不 fork gdb，不解析外部调试器输出。
2. **单一公共契约**：`include/veridoc.h` 是平台无关 API；上层 CLI 与公共逻辑不感知后端差异。
3. **文档即规格**：`src/docs.c` 里的每条命令文档与实际实现逐条对应，`help <命令>` 是权威说明。
4. **可复现性**：`trace` 记录程序路径，`source` 记录调试操作；`debug` / `inject` 让目标真的执行代码。
5. **Windows 一等公民**：PE/COFF、Win64 调用约定、`SeDebugPrivilege`、DLL 注入都是显式实现，不是“后面再说”。
6. **可读的 C**：不追求极端抽象，桩代码、字节布局、调用约定都写在注释里，方便极客逐行审计。

**非目标**：PDB、ARM 监视点、gdb 全量命令兼容、多进程调试、远程调试协议、GUI。

---

## 2. 目录与模块图

```
include/veridoc.h              公共 API（平台无关）
src/
├── main.c                     CLI：readline/fgets、命令分发、trace/source、x/display
├── api.c                      公共逻辑：调用栈、帧选择、表达式入口、jump、断点控制 API
├── docs.c / docs.h            精确内建文档（help 的数据源）
├── var_eval.c                 DWARF location 解释器 + C 表达式求值 + 复合类型解码
├── util.c / source.c          通用工具与源码查看支撑
├── inject_common.c            注入编排：写桩、改 rip/rsp、读回结果、恢复现场
└── platform/
    ├── breakpoint_common.c    断点表：分配、查找、启用/禁用、字节插入/恢复
    ├── thread_common.c        线程表与焦点线程管理
    ├── disasm_capstone.c      Capstone 统一反汇编
    ├── posix/
    │   ├── backend.c          ptrace 进程控制、寄存器/内存、等待循环、单步、vd_call
    │   ├── elf_info.c         ELF 符号表
    │   ├── pie.c              PIE 加载基址（/proc/<pid>/maps 精确匹配）
    │   ├── siginfo.c          信号工具
    │   ├── dwarf_info.c       DWARF 行号表
    │   ├── dwarf_vars.c       DWARF 变量/CFI/聚合类型/STL/位域（Windows 也复用）
    │   ├── dwarf_stub.c       无 DWARF 降级桩
    │   └── inject_posix.c     远程 mmap、dlopen 地址解析、路径编码
    └── windows/
        ├── backend.c          Debug API 事件循环、上下文、vd_call
        ├── pe_info.c          PE 头/节/导出表/COFF 符号、全局变量补充
        ├── inject.c           VirtualAllocEx、LoadLibraryW 地址、UTF-16
        └── dwarf_lines.c      PE 内嵌 DWARF 行号（可选）
tools/vm/                      QEMU 裸机 PE 加载验证（不依赖 Windows 镜像）
tests/                         209 项端到端测试 + PE DWARF harness
.github/workflows/             CI 与 Release
```

**关键复用点**：`dwarf_vars.c` 同时服务 POSIX 与 Windows。Windows 侧只需提供 `vd_dwarf_addr_base()` 做 VA→RVA 归一化，变量/CFI/STL 解码逻辑完全一致。

---

## 3. 公共 API 契约

`vd_debugger_t` 是不透明对象。调用者只能通过这些函数操作它：

| 类别 | 代表 API |
|---|---|
| 生命周期 | `vd_create` / `vd_destroy` / `vd_load` / `vd_set_args` |
| 进程控制 | `vd_run` / `vd_attach` / `vd_detach` / `vd_continue` / `vd_kill` / `vd_wait` |
| 步进 | `vd_step` / `vd_next` / `vd_stepi` / `vd_nexti` / `vd_finish` / `vd_until` / `vd_jump` |
| 断点 | `vd_break` / `vd_break_cond` / `vd_break_temp` / `vd_break_set_condition` / `vd_break_set_ignore` / `vd_break_set_enabled` / `vd_delete_breakpoint` / `vd_breakpoints` |
| 数据断点 | `vd_watch` / `vd_delete_watchpoint` / `vd_watchpoints` |
| 信号捕获 | `vd_catch` / `vd_delete_catchpoint` / `vd_catchpoints` / `vd_caught_signal` |
| 寄存器/内存 | `vd_get_regs` / `vd_set_regs` / `vd_set_reg` / `vd_read_mem` / `vd_write_mem` |
| 符号/源码 | `vd_resolve_symbol` / `vd_resolve_line` / `vd_addr_to_line` / `vd_addr_to_func` / `vd_load_base` / `vd_list_source` |
| 栈/变量 | `vd_backtrace` / `vd_frame_select` / `vd_info_locals` / `vd_set_variable` / `vd_eval` |
| 线程 | `vd_list_threads` / `vd_select_thread` / `vd_current_thread` |
| 特殊能力 | `vd_call`（目标内调用函数）/ `vd_inject_dll`（注入） |

错误码 `vd_status_t` 区分 `VD_ERR_STATE`（状态不对）、`VD_ERR_NOTFOUND`（符号/断点没找到）、`VD_ERR_NOTSUP`（平台不支持）、`VD_ERR_PARSE`（解析失败）等。CLI 会翻译成中文提示，库调用者可以直接判断。

---

## 4. 生命周期与状态机

```
        vd_create()
             │
             v
      ┌─────────────┐
      │  未加载     │
      └──────┬──────┘
             │ vd_load(path)
             v
      ┌─────────────┐   vd_run / vd_attach
      │  已加载     │ ────────────────>  ┌──────────┐
      └──────┬──────┘                    │ 运行中   │
             ^                           └────┬─────┘
             │ vd_destroy                     │ 停止事件
             │                                v
             │                         ┌──────────────┐
             └─────────────────────── │ 停止状态     │
                    vd_destroy         └──────┬───────┘
                                              │ continue/step...
                                              └──────> 运行中
```

几个容易忽略的状态细节：

- `vd_destroy` 对 `run` 启动的目标调用 `vd_kill`，对 `attach` 接入的目标调用 `vd_detach`。这是“attach 来的进程属于用户”的明确规则。
- 重新 `vd_load` 会清线程表、断点、符号与行号缓存，否则同一进程里重复加载会导致编号错位。
- `vd_continue` / `step*` 返回时，调试器一定处于“停止状态”；`vd_wait` 返回停止信号编号（>0）或负数错误。
- 注入与 `vd_call` 会临时改写 `rip`/`rsp`，但必须在任何失败路径上都恢复原寄存器，否则目标会停在桩里。

---

## 5. 平台抽象层怎么工作

后端不需要实现全部 API。公共层负责：

- 断点、监视点、捕获点的数据结构与编号；
- 帧选择与变量求值；
- 反汇编、源码查看、trace 格式；
- 注入编排（`inject_common.c`）。

平台层只实现强相关原语：

| 原语 | POSIX | Windows |
|---|---|---|
| 进程启动/附加 | `fork + PTRACE_TRACEME` / `PTRACE_ATTACH` | `CreateProcess(DEBUG_PROCESS)` / `DebugActiveProcess` |
| 等待停止 | `waitpid` + 线程事件解析 | `WaitForDebugEvent` |
| 读写寄存器 | `PTRACE_GETREGS/SETREGS` | `GetThreadContext/SetThreadContext` |
| 读写内存 | `PTRACE_PEEKTEXT/POKETEXT` | `ReadProcessMemory/WriteProcessMemory` |
| 单步 | `PTRACE_SINGLESTEP` + `TF` 标志 | `TF` 标志 + 调试事件 |
| 断点字节 | `PTRACE_POKETEXT` | `WriteProcessMemory` |
| 可执行内存 | 远程 `mmap`（借 libc 的 `syscall; ret`） | `VirtualAllocEx` |
| 装载函数地址 | `dlsym` + `dl_iterate_phdr` + `/proc/pid/maps` | `GetProcAddress` + Toolhelp 模块快照 |
| 符号表 | ELF SYMTAB/DYNSYM | PE 导出表 + COFF 符号表 |
| 行号/变量 | libdwarf | 可选 libdwarf（PE 内嵌 DWARF） |

这种切法让 `src/var_eval.c`、`src/inject_common.c`、`src/platform/breakpoint_common.c` 完全平台无关。

---

## 6. 断点引擎

### 6.1 数据结构

```c
typedef struct vd_breakpoint {
    unsigned long long addr;      /* 运行时地址 */
    unsigned long rel_addr;       /* 符号/DWARF 原始地址 */
    unsigned long orig_byte;      /* 被替换的原字节 */
    char *location;               /* 用户给的位置描述 */
    char *condition;              /* NULL = 无条件 */
    int enabled;                  /* 用户可见开关 */
    int activated;                /* 是否已写入进程内存 */
    int hit_count;
    int temporary;                /* tbreak / until */
    int ignore_count;
} vd_breakpoint_t;
```

`enabled` 与 `activated` 分开是关键：**用户意图**和**内存现状**不是一回事。`disable` 只改 `enabled` 并恢复字节；`enable` 才重新写 0xCC。`vd_bp_insert_byte()` 跳过 `!enabled`；`vd_bp_restore_byte()` 只恢复 `activated` 过的地址，避免误改从未写过的指令首字节。

### 6.2 命中处理顺序

```
停止事件
  ├─ 非 SIGTRAP 且命中 catch 点 → 报告信号，计入 catch 命中
  ├─ 非 SIGTRAP 普通信号       → 报告一次，继续时交还程序
  ├─ SIGTRAP 且 DR6 有位       → 监视点命中
  └─ SIGTRAP 且 rip-1 有断点
        ├─ hit_count++
        ├─ 恢复原字节，rip 回退到断点地址
        ├─ ignore_count > 0 → 跳过（不计入条件）
        ├─ condition 为假   → 跳过
        ├─ until 跳过地址   → 跳过
        ├─ temporary        → 删除条目
        └─ 返回给用户
```

“跳过”不是简单 `continue`：Veridoc 先 `PTRACE_SINGLESTEP` 越过原指令，再重新插入断点并继续。否则会立刻再次命中同一地址形成死循环。

### 6.3 条件求值

条件由 `vd_eval_condition()` 求值，使用命中处的实时寄存器和当前帧上下文。求值前会 `vd_frame_reset()`，避免用户之前 `up` / `frame 1` 的选帧残留影响判断；求值后再 reset 一次。

条件表达式与 `print` 共用变量查找链（见 §7），所以全局变量、数组索引、结构体路径都能直接出现在 `if` 后面。

### 6.4 一次性断点与 until

`tbreak` 设置 `temporary=1`，命中后先恢复字节、回退 rip，再从表中删除。`until` 复用同一机制，并用 `until_skip_addr` 跳过循环首行断点的重复命中，直到到达行号更大的下一条语句。

---

## 7. 表达式与变量系统

对应 [INDEX.md](INDEX.md) 中“`print` 为什么能读全局变量”的问题。

### 7.1 两层表达式

Veridoc 里有两套“表达式”，不要混淆：

| 层 | 输入 | 用途 |
|---|---|---|
| DWARF location 表达式 | `var->ops[]` 操作码 | 由编译器生成，描述变量在哪里 |
| C 风格表达式 | 用户字符串 | `print`、`condition`、`x` 地址、`display` |

`var_eval.c` 先解释 DWARF 操作码得到变量的原始值/地址，再按类型格式化；C 表达式解析器再把变量名、寄存器、字面量和运算符组合起来。

### 7.2 DWARF location 解释器

支持的操作码包括：

- `DW_OP_lit0..lit31` / `reg0..reg31` / `breg0..breg31`
- `DW_OP_addr`（自动加 `load_base`）
- `DW_OP_call_frame_cfa`、`DW_OP_fbreg`
- `DW_OP_const*u/s`、`DW_OP_plus_uconst`
- `DW_OP_deref` / `deref_size`
- `DW_OP_plus` / `minus` / `mul` / `neg`
- `DW_OP_stack_value`

CFA 由 CFI 解释器根据当前 `rip` 计算。`fbreg` = CFA + offset，这正是大多数 `-O0` 局部变量的定位方式。

### 7.3 变量查找链

```
eval_scoped_var()
  ├─ 当前 func 的 DW_TAG_variable / formal_parameter
  ├─ <globals> 伪函数（CU 顶层 DW_TAG_variable）
  └─ 符号表（vd_eval_global_symbol）
```

Windows/MinGW 的全局变量是**静态符号**，不会进入 COFF 符号表。`pe_info.c` 解析 DWARF 时把 CU 顶层 `DW_TAG_variable` 挂到一个伪函数 `<globals>` 下，`high = (unsigned long)-1`，让查找链能命中它。`find_globals_func()` 专门找这个伪作用域。

### 7.4 复合类型解码

- 结构体/类：按 `DW_AT_data_member_location` 累加偏移；继承基类按 DWARF 偏移累加。
- 数组：按元素类型与下标计算偏移。
- `std::vector<T>`：沿继承链找 `_M_start` / `_M_finish`，元素数 = `(finish - start) / sizeof(T)`。
- `std::string`：SSO 判断内部缓冲指针是否指向对象自身；否则读堆指针与长度。
- `std::map<K,V>`：中序遍历红黑树节点（`_M_left` / `_M_right` / `_M_parent`），从 `_Val` 模板参数动态加载 pair 类型。
- 位域：按 `DW_AT_bit_size` / `bit_offset` 提取并对有符号位域做符号扩展；写入用读-改-写。

全部是 DWARF + 内存读取，**不调用被调试进程里的 C++ 运行时**。

### 7.5 C 表达式求值

递归下降解析器：`cond_or → cond_and → cond_cmp → cond_add → cond_mul → cond_unary → cond_primary`。

- 寄存器名优先于变量名；`$` 前缀只对寄存器有效。
- 变量名一直读到运算符边界，`->` 会被识别为路径而不是减号。
- 变量解析失败即报错，不会静默返回 0。
- 数值内部用 `double`，`%` 先转 `long long`。超过 2^53 的整数精度不可靠。

### 7.6 内存写入

`set` 走 `vd_set_variable()`：按 DWARF location 得到地址，按 `DW_AT_encoding` 把用户输入解析成机器字节，再 `vd_write_mem()`。位域单独走读-改-写，避免覆盖相邻位。

---

## 8. POSIX 后端

### 8.1 启动与等待

`vd_run()`：`fork` → 子进程 `PTRACE_TRACEME` + `execve` → 父进程 `waitpid` 接住入口处的 `SIGTRAP`。

`vd_wait()` 的循环要同时处理：

- 主线程退出 / 被信号终止；
- `PTRACE_O_TRACECLONE` 带来的新线程事件；
- 焦点线程的停止信号；
- all-stop 期间其它线程投递的 `SIGSTOP`。

### 8.2 多线程

`thread_common.c` 维护编号（从 1 开始）、系统 TID、停止状态、停止地址与源码位置。`vd_select_thread()` 只允许切到停止状态的线程。

命中断点时，其它线程被 `SIGSTOP` 冻结（all-stop）。这样恢复断点字节、单步越过、重新插入的窗口期内，不会有另一个线程踩到同一个 0xCC。

### 8.3 PIE 基址

`pie.c` 读 `/proc/<pid>/maps`，按**完整映像路径精确匹配**偏移为 0 的映射行，得到加载基址。非 PIE 文件基址为 0，不会被误加。

符号表、DWARF `DW_OP_addr`、`x main+8`、`jump main` 都要用这个基址。

### 8.4 信号语义

- 信号第一次到达调试器：报告位置并 `signal_reported = 1`。
- `continue`：把信号原样交给内核。有处理器则重新投递，无处理器则默认动作。
- `catch`：对指定信号额外计入命中次数并停在现场。

`SIGTRAP` 被断点/单步/监视点独占，不允许 `catch`。

### 8.5 单步策略

- `stepi`：`PTRACE_SINGLESTEP` 一条指令。
- `nexti`：若当前指令是 `call`，在返回地址放临时断点并继续。
- `step` / `next`：循环 `stepi`，直到 `vd_addr_to_line()` 的行号变化；`next` 额外跳过函数调用。
- `finish`：在当前函数返回地址放临时断点。
- `until`：临时断点 + `until_skip_addr` 过滤循环回边。

### 8.6 函数调用（`vd_call`）

SysV x64 桩：

```
mov rdi/rsi/rdx/rcx, 参数
mov rax, 目标函数
sub rsp, 8           ; call 后满足 16 字节栈对齐
call rax
mov [结果槽], rax
int3
```

旧版靠“返回地址写 0 触发 SIGSEGV”判断结束，既不可靠也分不清正常返回和崩溃；现在只有 `SIGTRAP` 才算成功。

---

## 9. 注入与调用原语

`src/inject_common.c` 是平台无关的编排层，四个平台原语由后端提供：

```
vd_inject_alloc()          目标进程里申请可执行内存
vd_inject_free()           释放（POSIX 靠恢复 rsp，Windows 用 VirtualFreeEx）
vd_inject_loadlib_addr()   LoadLibraryW / dlopen 在目标里的地址
vd_inject_path_to_wide()   路径编码（UTF-16 / UTF-8）
vd_inject_continue()       裸放行到桩尾 int3（不能走 vd_continue）
```

### 9.1 为什么不用远程线程

`CreateRemoteThread` 会让目标短暂多出一个线程并真正跑起来，与调试事件流互相干扰。Veridoc 借**当前已停止线程**的手执行桩：全程都在调试器控制的停止点之间跳转，语义干净，注入完现场可完全恢复。

### 9.2 参数块布局

```
0x000000  桩代码（256 字节）
0x000100  路径字符串
0x000500  结果槽
0x0FF000  栈顶（向下生长，约 1MB 可用）
```

栈必须放在块内高位：POSIX 的匿名 mmap 紧贴 libc，向块下方生长会撞进别的映射；4KB 栈会被 `dlopen` 压穿，表现为 SIGSEGV 落在 libc 之外。1MB 是实测后定下的安全值。

### 9.3 桩的两段结构

```
[A] 准备参数 → call 装载函数
[B] 在 BACK_OFF(0xC0) 处：把 rax 写进结果槽 → int3
```

必须用 `call` 而不是“伪造返回地址 + jmp”。`dlopen` 内部会拿返回地址查所属模块；伪造的返回地址会让后续流程跳到映像之外，而且崩溃点非常稳定，看起来像桩写错了。

### 9.4 收尾不变量

- 只有 `stop_signal == 5`（SIGTRAP / EXCEPTION_BREAKPOINT 映射）才算成功；读到的 `rax` 不可信时以结果槽为准。
- 无论成功失败，都 `vd_set_regs(&saved)`，并把 `stop_signal` 清零、`stop_addr` 还原为原 `rip`。
- 必须用 `vd_inject_continue()`，不能用 `vd_continue()`：后者会检测“rip 处是否有断点”并单步越过，刚改好的 rip 会被抹掉。

Windows 侧的具体调用约定、权限与 PE 细节见 [WINDOWS_INJECTION.md](WINDOWS_INJECTION.md)。

---

## 10. Windows 后端

### 10.1 进程控制

- `CreateProcess(..., DEBUG_PROCESS, ...)` 或 `DebugActiveProcess(pid)`。
- `WaitForDebugEvent` 循环处理 `EXCEPTION_BREAKPOINT`、`EXCEPTION_SINGLE_STEP`、模块加载、线程创建、退出等事件。
- 异常码统一映射为 POSIX 风格信号编号，让上层 `catch` / 信号语义可以共用。

### 10.2 符号与全局变量

`pe_info.c` 的加载顺序：

1. 解析 PE 头、节表、数据目录；
2. 解析导出表：`IMAGE_DIRECTORY_ENTRY_EXPORT`，RVA→file offset，跳过 forwarder；
3. 按节属性区分函数/数据：RVA 落在可执行节为函数，否则为数据；
4. COFF 符号表补充：读 `PointerToSymbolTable` / `NumberOfSymbols` 与字符串表，过滤 `.text` 之类垃圾名和辅助记录；
5. 若启用 PE DWARF，再补 CU 顶层全局变量到 `<globals>`。

### 10.3 Win64 调用桩

```
mov rcx/rdx/r8/r9, 参数
mov rax, 目标函数
sub rsp, 0x28       ; 32 字节影子空间 + 8 字节对齐补偿
call rax
add rsp, 0x28
mov [结果槽], rax
int3
```

进函数时 `rsp % 16 == 8`。漏掉影子空间会被被调函数写坏栈；对齐错会在 CRT/SDK 函数里随机崩。

### 10.4 权限

`attach` 时尝试启用 `SeDebugPrivilege`（需管理员）。受保护进程（PPL，如 `lsass`）即使管理员也无法打开。注入对其它用户进程分配内存同样需要管理员。

---

## 11. 线程、信号与监视点

### 11.1 DR0–DR3

`watch` 把变量地址、宽度（1/2/4/8）与类型写入调试寄存器。x86 不支持纯读触发，`rwatch` 实际按读写生效。命中时读 DR6 的 B0–B3 判断哪个寄存器触发。

### 11.2 捕获点

`vd_catch_common_*` 维护信号编号、名称、启用状态与命中次数。POSIX 在 `waitpid` 停止路径上匹配；Windows 在异常事件映射后的编号上匹配。`SIGTRAP` 被保留给内部机制。

---

## 12. CLI 与内建文档

`main.c` 把一行输入切成命令与参数，然后走一长串 `strcmp` 分发。好处是行为透明、没有隐式注册机制；新增命令只需：

1. 在 `dispatch()` 里加分支；
2. 在 `src/docs.c` 加一条 `vd_doc_t`；
3. 在 `tests/run_tests.sh` 加断言；
4. 在 `docs/USER_MANUAL.md` 写详细说明。

Tab 补全直接遍历 `vd_doc_all()`，因此内建文档表同时是补全数据源。`help <命令>` 打印同一份记录的摘要、用法、说明与示例——文档不是外挂，而是代码的一部分。

---

## 13. 构建与验证钩子

- CMake 根据平台选择源文件与依赖；POSIX 才链接 `m dl`，Windows 跳过，避免 MinGW 交叉编译时报 `-ldl` 找不到。
- `VD_WITH_DWARF=OFF` 时编译 `dwarf_stub.c`，行号/局部变量降级但断点、反汇编、符号仍可用。
- `VD_WINDOWS_DWARF=ON` 且找到 MinGW libdwarf 时，把 `dwarf_vars.c` + `dwarf_lines.c` 编进 Windows 产物。
- CI 五条线：Linux 完整、Linux 精简、Windows 交叉、Windows 原生、PE DWARF harness。
- 裸机 QEMU 验证见 [BUILD_AND_CI.md](BUILD_AND_CI.md) 与 [WINDOWS_INJECTION.md](WINDOWS_INJECTION.md)。

---

## 14. 不变量与已知限制

### 14.1 必须保持的不变量

1. 断点 `enabled` 与 `activated` 分离；禁用断点不写 0xCC，未激活断点不恢复字节。
2. 跳过命中后必须单步越过原指令再重新插桩，否则死循环。
3. 注入/`vd_call` 的任何失败路径都要恢复寄存器现场。
4. 符号地址必须加 `load_base`；非 PIE 基址为 0。
5. Windows 侧只有 `SIGTRAP`（值 5）代表桩正常结束。

### 14.2 已知限制

- 仅 x86-64；ARM 监视点需要适配。
- MSVC PDB 不支持。
- 表达式内部用 `double`，超大整数精度受限。
- 位于寄存器中的变量不能 `set`，也不能 `watch`。
- 多进程跟随（`follow-fork-mode`）未实现。
- Windows 注入路径已实现，但 CI 只做交叉编译与基础验证；端到端注入回归在 POSIX 侧完成。
- `tools/vm/` 的裸机加载器只验证 PE 解析与跨映像调用，不调用依赖 CRT 初始化的 `vd_create()`。

---

## 15. 扩展指南

| 想加什么 | 改哪里 | 必做验证 |
|---|---|---|
| 新 CLI 命令 | `main.c` 分发 + `docs.c` 文档 + `USER_MANUAL.md` | `tests/run_tests.sh` 加断言 |
| 新 DWARF 类型 | `dwarf_vars.c` 的聚合解码 | `tests/fixtures/` 加夹具 + `check` |
| 新平台原语 | `internal.h` 声明 + 两个 backend 实现 | 双平台构建 + 交叉编译 |
| 新断点属性 | `veridoc.h` 结构体 + `breakpoint_common.c` + 命中路径 | 条件/ignore/enable 组合测试 |
| 新信号映射 | Windows backend 的异常码表 + `siginfo.c` | `catch` 测试 |

**原则**：任何新增能力都必须同时留下三样东西——代码、内建文档、端到端测试。否则它不算交付。

---

继续读：[BUILD_AND_CI.md](BUILD_AND_CI.md) 或 [WINDOWS_INJECTION.md](WINDOWS_INJECTION.md)。
