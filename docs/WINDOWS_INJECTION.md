# Windows 注入与函数调用深度指南

> 版本 0.2.1 · 最终归档版<br>
> 本文是 [ARCHITECTURE.md](ARCHITECTURE.md) §9–§10 的展开：为什么做、怎么做、哪里会崩、怎么验。

---

## 1. 为什么 Windows 方向值得单独做

Windows 调试有几个和 POSIX 根本不同的现实：

1. **有现成且好用的 DLL 注入机制**：`LoadLibraryW` 是系统导出的稳定入口，进程内加载任意 DLL 是很自然的“让目标执行代码”的方式。
2. **有调试权限**：管理员可启用 `SeDebugPrivilege`，对其它用户的进程做 attach、读写内存、改值。
3. **PE 与 COFF 的信息分布特殊**：导出表给的是 RVA，COFF 符号表不收录 MinGW 全局变量，全局变量主要在 DWARF 里。
4. **调用约定不同**：Win64 用 `rcx/rdx/r8/r9` + 32 字节影子空间，和 SysV 的 `rdi/rsi/rdx/rcx` 完全不是一回事。

Veridoc 没有把这些差异藏起来，而是逐条实现并在注释里写清楚。

---

## 2. 权限模型

### 2.1 `SeDebugPrivilege`

`attach` 时，Windows 后端尝试打开自身进程令牌并启用 `SeDebugPrivilege`：

- 成功：可附加同用户或其它用户的进程（受完整性级别与 PPL 限制）；
- 失败：只能附加同用户且未受保护的进程；
- PPL（Protected Process Light，如 `lsass`）：即使管理员也无法打开。

### 2.2 注入的权限要求

- 跨会话 / 跨用户 `VirtualAllocEx` + `WriteProcessMemory`：需要管理员。
- 目标与调试器同用户、同完整性级别：普通权限通常够。
- 存储 vs 执行：当前 `vd_inject_alloc()` 申请的是 `PAGE_READWRITE`。在启用 DEP 的系统上，如果页保护阻止执行桩，应改为 `PAGE_EXECUTE_READWRITE`。

> 验证状态：POSIX 注入路径有完整端到端回归（目标映射表里真的出现 `.so`，目标仍存活，坏路径如实报错）。Windows 路径已实现，但 CI 只做交叉编译与基础命令验证；上一条 DEP 注意事项属于真机部署时应首先确认的点。

---

## 3. PE 解析链

`pe_info.c` 的任务是把“用户给的名字”变成“运行时地址”。顺序如下：

### 3.1 读 PE 头与节表

- DOS 头 `e_lfanew` → `IMAGE_NT_HEADERS`；
- `FileHeader.NumberOfSections` → 节表；
- `OptionalHeader.ImageBase` 与 `SizeOfImage`；
- 数据目录偏移：PE32 为 96，PE32+ 为 112。

### 3.2 RVA → 文件偏移

节表项的 `VirtualAddress` / `VirtualSize` / `PointerToRawData` 决定映射关系：

```
if (rva >= section.VirtualAddress &&
    rva <  section.VirtualAddress + max(VirtualSize, SizeOfRawData))
    file_off = section.PointerToRawData + (rva - section.VirtualAddress);
```

导出表、导入表、COFF 符号的数据都要先过这一步。

### 3.3 导出表

`IMAGE_DIRECTORY_ENTRY_EXPORT` 指向 `IMAGE_EXPORT_DIRECTORY`：

- `NumberOfNames` 个名字指针；
- `AddressOfNames` / `AddressOfNameOrdinals` / `AddressOfFunctions`；
- 由 ordinal 找到函数 RVA。

**forwarder 跳过**：若函数 RVA 落在导出目录区间内，说明它是 `"DLL.Func"` 形式的转发字符串，不是真实代码地址。Veridoc 跳过它，避免把字符串当函数。

### 3.4 函数 vs 数据

按 RVA 所在节的属性判断：

- 落在可执行节（`IMAGE_SCN_MEM_EXECUTE`）→ 函数；
- 否则 → 数据符号。

`vd_sym_load()` 容量提升到 `1 << 20`，足以容纳真实工程规模。

### 3.5 COFF 符号表补充

`PointerToSymbolTable` / `NumberOfSymbols` 给出 COFF 表；字符串表紧跟其后。过滤规则：

- 跳过 `name[0] == '.'` 的节名伪符号（`.text`、`.data`）；
- 跳过首字符不是标识符首字符的垃圾名；
- 跳过辅助记录。

### 3.6 全局变量为什么单独处理

MinGW 把全局变量编成**静态符号**，不写进 COFF 符号表。普通符号查找找不到 `counter`。

解决方式：解析 PE 内嵌 DWARF 时，把 CU 顶层 `DW_TAG_variable` 收集起来，挂到一个伪函数：

```c
g.name = "<globals>";
g.low  = 0;
g.high = (unsigned long)-1;
```

`var_eval.c` 的 `find_globals_func()` 找到它，`eval_scoped_var()` 按“局部 → DWARF 全局 → 符号表”顺序查。于是这些写法都能工作：

```
p counter
p counter + 1
p table[3]
break tick if counter == 100
watch table[2]
set counter = 4242
```

同名时局部优先，符合 C 作用域规则。

---

## 4. Win64 调用约定与桩

### 4.1 规则

| 项目 | Win64 x64 |
|---|---|
| 前 4 个整数参数 | `rcx` / `rdx` / `r8` / `r9` |
| 影子空间 | 调用方预留 32 字节，被调函数可随意写入 |
| 栈对齐 | 进入函数时 `rsp % 16 == 8` |
| 返回值 | `rax` |

### 4.2 `debug` 用的调用桩

```
mov rcx, a1
mov rdx, a2
mov r8,  a3
mov r9,  a4
mov rax, 目标函数
sub rsp, 0x28       ; 32 字节影子空间 + 8 字节对齐补偿
call rax
add rsp, 0x28
mov rdx, 结果槽
mov [rdx], rax
int3
```

`sub rsp, 0x28` 的算术：调用前把 `rsp` 对齐到 16，`sub 0x28` 后是 `16n-0x28`，`call` 再压 8 字节，进函数时变成 `16n-0x30 ≡ 8 (mod 16)`，正好符合要求。

漏掉影子空间，被调函数会把参数写进调用方的返回地址附近；对齐错则会在 CRT / SDK 函数里随机崩溃。

### 4.3 结束判定

旧版把返回地址写成 0，靠 `rip=0` 触发 SIGSEGV 判断函数返回。这不可靠：

- `rip=0` 可能被别的路径撞上；
- 分不清“正常返回”和“崩在半路”。

现在桩尾统一 `int3`。只有 `EXCEPTION_BREAKPOINT` 映射成的信号 `5` 才算成功；其它信号（如访问违例映射的 11）一律当失败，哪怕结果槽里“看起来”有个值也不能信。

代码里必须在恢复寄存器**之前**把 `stop_signal` 读走，因为复原流程会把它清零：

```c
int stop_sig = (int)dbg->stop_signal;
vd_set_regs(dbg, &saved);
dbg->stop_signal = 0;
if (rc == VD_OK && stop_sig == 5) retcode = VD_OK;
```

---

## 5. DLL 注入全流程

### 5.1 高层步骤

1. 目标进程停在断点上（通常通过 `attach`）。
2. 解析目标进程里 `LoadLibraryW` 的真实地址（ASLR 下与本进程不同）。
3. 申请一块远程内存：Windows 用 `VirtualAllocEx`。
4. 构造参数块与桩代码，整体写入目标进程。
5. 保存 `vd_regs_t`，把 `rip` 指向桩、`rsp` 指向块内栈顶。
6. 用 `vd_inject_continue()` 放行，等桩尾 `int3`。
7. 读回结果槽/rax，恢复寄存器，释放远程内存。
8. 返回模块加载基址；调试器现场干净，可继续 `continue` / `step`。

### 5.2 为什么不用 `CreateRemoteThread`

`CreateRemoteThread` 会让目标短暂多出一个线程并真正跑起来，和 `WaitForDebugEvent` 事件流互相干扰，还会破坏“目标停在断点上”的语义。

借当前线程执行桩则全程都在调试器控制的停止点之间跳转：改 `rip` → 跑一段 → `int3` 停回 → 还原。现场语义干净。

### 5.3 装载函数地址怎么算

```
本进程 kernel32 基址        GetModuleHandleW(L"kernel32.dll")
本进程 LoadLibraryW 地址    GetProcAddress(k32, "LoadLibraryW")
rva = LoadLibraryW - kernel32 基址

目标 kernel32 基址          CreateToolhelp32Snapshot + Module32FirstW/NextW
目标 LoadLibraryW 地址      目标基址 + rva
```

两边基址因 ASLR 不同，必须分别取。`rva` 不能直接拿本进程绝对地址用。

### 5.4 参数块布局

```
0x000000  桩代码（256 字节，nop 填充便于反汇编）
0x000100  路径 UTF-16LE 字符串
0x000500  结果槽（8 字节）
0x0FF000  栈顶（向下生长，约 1MB 可用）
```

栈放在块内高位，避免压到桩和路径。POSIX 侧之所以定成 1MB，是因为 `dlopen` 会用到几 KB 到几十 KB 栈；4KB 会被压穿，崩溃点落在 libc 之外，极难排查。Windows 侧沿用同一布局。

### 5.5 桩代码

```
mov rcx, <参数块+0x100>     ; LoadLibraryW(path)
mov rax, <LoadLibraryW>
sub rsp, 0x28
call rax
add rsp, 0x28
[pad 到 BACK_OFF 0xC0]
mov rdx, <参数块+0x500>
mov [rdx], rax
int3
```

BACK_OFF 固定为 `0xC0`，因为 `call rax` 返回时必须正好落到写结果的那一段。填充用 `nop`，反汇编时更好看。

### 5.6 收尾不变量

- `vd_inject_continue()` 不能换成 `vd_continue()`：后者会检测“当前 rip 处是否有断点”并单步越过，刚改好的 rip 会被抹掉。
- 成功/失败都要 `vd_set_regs(&saved)`，`stop_signal = 0`，`stop_addr = saved.rip`。
- 结果槽为 0 但 `rax` 非 0 时退回 `rax`，防止桩被中途打断导致误判。
- 返回 0 表示装载失败：路径不存在、位数不匹配、依赖缺失或基址算错。

---

## 6. 与 POSIX 注入的对照

| 环节 | Windows | POSIX |
|---|---|---|
| 可执行内存 | `VirtualAllocEx` | 远程 `mmap`（借 libc 的 `syscall; ret`） |
| 装载函数 | `LoadLibraryW` | `dlopen` |
| 路径编码 | UTF-16LE（`MultiByteToWideChar`） | UTF-8 原样 |
| 参数寄存器 | `rcx` | `rdi` + `rsi=RTLD_LAZY` |
| 栈调整 | `sub rsp,0x28` | `sub rsp,8` |
| 装载函数定位 | `GetProcAddress` + Toolhelp 快照 | `dlsym` + `dl_iterate_phdr` + `/proc/pid/maps` |
| 远程线程 | 不用 | 不用 |
| 端到端回归 | 未做（CI 仅构建 + 基础命令） | 已做（映射表确认 + 目标存活 + 错误路径） |

POSIX 侧有个特别坑：`dlopen` 在某些发行版里其实住在 `ld.so` 而不是 `libc.so.6`。如果拿 libc 基址去减 `ld.so` 里的地址，偏移是垃圾，注入后必然跳到映像外。Veridoc 用 `dl_iterate_phdr` 反查“这个地址落在哪个模块”，再在目标 `/proc/<pid>/maps` 里找同名模块基址，修正了这一点。

---

## 7. 排错手册

### 7.1 打开追踪

```bash
VD_INJECT_TRACE=1 VD_INJECT_DEBUG=1 veridoc
```

| 变量 | 输出 |
|---|---|
| `VD_INJECT_TRACE` | 注入块、桩、路径、栈顶、`loadlib`、`fs_base`；失败时崩溃现场 `rip`/`rsp`/`rbp`/`rdi`/`rsi` 与栈顶三个值 |
| `VD_INJECT_DEBUG` | POSIX 下 `dlopen` 所在库、本进程/目标基址、RVA |

### 7.2 判断顺序

1. **装载函数地址是否落在目标某个 `r-x` 段内**  
   不在 → 基址算错。Windows 检查 Toolhelp 快照里 kernel32 基址；POSIX 检查 `/proc/<pid>/maps` 同名模块。
2. **崩溃 `rip` 是否落在映像之外**  
   是 → 多半跳到了坏指针，或 forwarder 没跳过，或路径编码错误。
3. **`rax` / 结果槽是否为 0**  
   是 → 装载函数本身失败：路径、位数、依赖、权限。
4. **是否停在桩尾 `int3`**  
   不是 → 调用中途崩溃；`vd_call` / 注入都会如实返回失败，不会假装成功。

### 7.3 常见现象

| 现象 | 原因 |
|---|---|
| 注入返回 0 | 路径不存在 / 位数不匹配 / 依赖缺失 / 基址错 |
| 崩溃在 libc 之外 | 远程 mmap 失败，或栈压穿，或 `dlopen` 模块基址算错 |
| `rip` 恰好等于桩地址但一条都没执行 | 桩所在页不可执行（NX/DEP）；检查 `VirtualAllocEx` 的保护标志 |
| 函数名断不下 | PE 导出表 forwarder、C++ mangled 名、或 COFF 垃圾符号过滤 |
| 全局变量读不到 | 没开 PE DWARF；MinGW 全局变量不在 COFF 符号表 |
| attach 失败 | 未启用 `SeDebugPrivilege` 或目标是 PPL |

---

## 8. QEMU 裸机验证：不靠 Windows 也能验 PE

### 8.1 它验证了什么

`tools/vm/` 把真实构建的 `veridoc.dll` 用 `fw_cfg` 喂给自制 Multiboot 加载器，在裸机长模式下当普通 PE 加载执行。它验证：

- PE32/PE32+ 字段差异（`ImageBase` 4/8 字节、thunk 4/8 字节、数据目录偏移 96/112）；
- 节展开；
- 导出表按名字查询；
- 导入桩；
- 32→64 位模式切换；
- 跨映像函数调用（真实 PE 代码返回 `"veridoc 版本 = 0.2.1"`）。

它**不验证**：DLL 注入、`vd_create()`（依赖 CRT 初始化）、Win32 Debug API 事件循环。

### 8.2 两个链接陷阱

| 陷阱 | 说明 |
|---|---|
| `-Wl,export.def` | `.def` 必须经 `-Wl` 传给链接器；直接写在 gcc 命令行会被当输入文件，结果没有导出表 |
| `--image-base,0x400000` | MinGW 默认 `ImageBase` 超 32 位，裸机 `u32` 截断后节展开到别处，导出表读出全是 0 |

### 8.3 运行

```bash
cd tools/vm && bash build.sh && bash run.sh
```

完整输出与构建链路见 [BUILD_AND_CI.md §6](BUILD_AND_CI.md)。

---

## 9. 诚实结论

Windows 方向的“可复现性”能力是真实写出来的：PE 解析、导出表、COFF 补充、DWARF 全局变量、Win64 调用桩、`LoadLibraryW` 注入、`SeDebugPrivilege`、裸机 PE 执行都有代码和文档。

但要区分验证等级：

| 能力 | 验证等级 |
|---|---|
| Win64 `debug` 调用桩生成与现场恢复 | 代码实现完整；Windows 真机端到端未纳入 CI |
| DLL 注入 | 代码实现完整；真机端到端未纳入 CI；DEP 下需确认页保护 |
| PE / COFF / 导出表解析 | PE DWARF harness + QEMU 裸机加载验证 |
| POSIX `debug` / `.so` 注入 | 209 项端到端测试覆盖 |
| 裸机 PE 代码执行 | QEMU 实测通过 |

这也正是归档文档要保留的信息：能力是真的，边界也要写清楚。

---

继续读：[TESTING.md](TESTING.md) 看验证矩阵，或 [FAQ_AND_LIMITATIONS.md](FAQ_AND_LIMITATIONS.md) 看整体取舍。
