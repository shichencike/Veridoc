# Veridoc 实战调试体会

> 用另一种编译型语言（C++）和真实开源项目（Lua 5.4）实际调试后的记录。
> 所有结论均为实测，含与 gdb 的对照。

## 第一轮：C++ 程序

### 被调试程序

`tests/fixtures/cpp_demo.cpp`：含 `Box` 类（带 `const` 成员函数）、递归函数 `fib`、
`g++ -g -O0` 编译（PIE）。目的：检验 C++ 名称、prologue、类成员、调用栈。

### 发现与修复

| # | 现象 | 根因 | 修复 |
|---|---|---|---|
| 1 | `break fibonacci(int)` 报"符号未找到" | ELF 符号表存的是 Itanium ABI mangled 名 `_Z9fibonaccii` | `vd_demangle()` 通过 `dlopen` 动态加载 `__cxa_demangle`，`vd_sym_lookup()` 同时匹配原名与反修饰名 |
| 2 | `where` / `backtrace` 显示 `_Z9fibonaccii` | 地址反查返回原始符号 | `vd_sym_by_addr()` 输出反修饰名 |
| 3 | 断点刚命中时 `print n` 是垃圾值、`backtrace` 指向 libc | 断点停在函数入口，prologue（`push rbp; mov rsp,rbp`）尚未执行，帧指针链和 DWARF location 都无效 | `vd_prologue_end()` 用行号表把函数断点推进到函数体第一行；gdb 默认行为一致 |
| 4 | `break Circle::area() const` 被误判为"文件:行号" | `::` 中的冒号触发了行号解析分支 | `vd_break()` 改为先查符号表，失败且冒号后全为数字才按行号解析 |
| 5 | 成员函数无局部变量、`print this` 失败 | C++ 成员函数把名字/参数放在 `DW_AT_specification` 指向的声明 DIE，加载器跳过了 | `process_subprogram()` 解引用 specification DIE，并从两处收集变量 |

### 与 gdb 的对照

在函数 prologue 中间点（0x2451，`mov rsp,rbp` 前），gdb 同样显示 `n = 32767` 垃圾值——
这是 DWARF 语义限制，不是实现缺陷。跳过 prologue 后两者都得到 `n = 10`，调用栈都正确显示
`fibonacci(int) <- main`。

### 结论

C++ 的 Itanium ABI 数据模型（mangled 名、specification DIE、prologue）都能在纯 C 实现里
正确处理，无需 C++ 运行时链接依赖（demangle 用动态加载，缺失时自动降级）。

## 第二轮：真实开源项目 Lua 5.4.6

### 项目与编译

从 https://www.lua.org/ftp/lua-5.4.6.tar.gz 下载，用 `make MYCFLAGS="-g -O0" linux` 编译。
测试脚本 `calc.lua` 是一个递归求斐波那契的 Lua 片段。这是一份约 3 万行 C 的真实工程，
包含 1085 个带 DWARF 描述的函数。

### 实测结果

| 场景 | 结果 |
|---|---|
| 加载符号与 DWARF | 1085 个函数成功解码，变量/CFI 缓存建立 |
| `break pmain` + 参数 | `run <脚本>` 正确传参；走到初始化后 `argc = 1` 与 gdb 一致 |
| `info locals`（pmain） | 6 个变量，类型正确（`L`/`argv` 指针，`argc`/`script` 为 int） |
| 13 帧调用栈 | `luaL_loadfilex <- dofile <- pmain <- precallC <- luaD_precall <- ccall <- luaD_callnoyield <- f_call <- luaD_rawrunprotected <- luaD_pcall <- lua_pcallk <- main` 全部正确解析函数名与源码行号 |
| `break luaL_loadfilex` | 正确停在 lauxlib.c:783，`info locals` 显示 8 个变量 |
| `set mode = 0` | 写入成功，`print mode` 读回一致 |

> 说明：刚进入函数时局部变量显示未初始化的栈垃圾值（如 `argc = 21845`）与 gdb 行为一致；
> 走到初始化语句后即得到正确值。

### 体验结论

1. **符号规模不是瓶颈**：1085 个函数的 DWARF 加载与按名查找响应正常。
2. **RVA/PIE 处理可靠**：真实项目的 PIE 基址下断点、反查符号、回溯 13 帧均正确。
3. **类型编码精确**：指针显示为 `0x…`，`int` 显示为有符号数，与 DWARF `DW_AT_encoding` 一致。
4. **set 在真实工程中可用**：按 location 表达式写回被调试进程内存，读回验证通过。

## 第三轮：结构体/类成员展开

### 被调试程序

`tests/fixtures/struct_demo.c`（嵌套结构体 `Line{Point a; Point b; double length}`）与
`tests/fixtures/ptr_demo.c`（栈上指针 `pp->x`）；C++ 复用 `Box::get() const` 验证 `this->value_`。
均以 `gcc/g++ -g -O0` 编译。

### 实测结果

| 场景 | 结果 |
|---|---|
| `print p` | `{x = 3, y = 7}` 聚合摘要，字段名与 gdb 一致 |
| `print p.x` / `p.y` | `3` / `7` |
| `print line` | `{a = {x = 1, y = 2}, b = {x = 4, y = 6}, length = 5}` |
| `print line.a.y` / `line.b.x` | `2` / `4`，嵌套偏移累加正确 |
| `print line.length` | `5`，按 `DW_ATE_float` 格式化 |
| `print pp->x` | `3`，栈上指针先解引用再取成员 |
| `print this->value_` | `4`，C++ 指针类型经 `DW_AT_type` 取指向的聚合类型 |
| `set line.b.x = 99` / `set pp->x = 42` / `set this->value_ = 9` | 写入后读回一致 |

> 说明：结构体初始化由多条指令完成，须停在初始化完成后的行号断点（如 `struct_demo.c:18`）
> 才能读到完整值；停在初始化语句中间会看到部分初始化的值，与 gdb 行为一致。

### 与 gdb 的对照

单行成员函数（如 `double get() const { return value_; }`）暴露了一个缺陷：入口与函数体首条
指令同行号，原 `vd_prologue_end()` 找不到“不同行”条目，无法跳过 prologue；此时 `this` 的
`DW_OP_fbreg: -24` 依赖尚未建立的 CFA，`this` 读到错误栈地址，`this->value_` 是垃圾值。
gdb 在断点命中后实际上停在 prologue 之后的首条指令（0x1222）。修复方式是回退取入口后第一个
行号条目（编译器正好为 prologue 结束后的指令生成该条目），POSIX 与 Windows PE 两端同步。
修复后 `this->value_ = 4`，与 gdb 完全一致。

### 结论

DWARF 聚合类型（structure/class/union）的成员、继承基类偏移、`DW_OP_plus_uconst` 成员偏移
都能在纯 C 层解码为类型树；`->` 通过指针类型的 `DW_AT_type` 关联到指向类型即可统一求值，
无需引入 C++ 运行时。

## 第四轮：数组与指针索引

### 被调试程序

`tests/fixtures/array_demo.c`：定长整型数组 `nums[4]`、结构体数组 `pts[2]` 与指向数组的指针 `p`。
`gcc -g -O0` 编译，断点设在全部变量初始化完成后的第 9 行。

### 实测结果

| 场景 | 结果 |
|---|---|
| `print nums` | `[10, 20, 30, 40]` 数组摘要 |
| `print nums[1]` | `20` |
| `print pts` | `[{x = 1, y = 2}, {x = 3, y = 4}]`，结构体数组逐元素展开 |
| `print pts[1].x` | `3`，索引后再取成员 |
| `print p` | `0x7ffe…`，显示指针值而非变量自身地址 |
| `print p[2]` | `30`，按指向类型大小（4 字节）计算步长 |
| `set nums[2] = 99` / `set pts[0].y = 77` | 写入后读回一致 |

> 实现要点：`DW_TAG_array_type` 的元素类型来自 `DW_AT_type`，元素个数来自 subrange 的
> `DW_AT_upper_bound + 1`；数组与指针统一用 `elem_size` 作为索引步长。另外 `->` 解引用时必须
> 从指针类型的 `elem_type` 而非指针类型本身开始查找成员，否则会退化成“找不到成员”。

### 结论

数组访问与结构体展开复用同一套类型树和路径解析器，`arr[i]` 与 `obj.field` 可任意组合
（如 `pts[1].x`），无需为数组单独实现一套求值逻辑。

## 已知边界（实测）

- 复合类型已支持 C/C++ 结构体/类/联合体与数组的展开（嵌套路径、`ptr->field`、`this->field`、
  `arr[i]`、`p[i]` 与聚合摘要），但多维数组索引、C++ STL 容器（如 `std::vector`）元素仍需
  专门解析；DWARF 复杂 location 操作码（如 `DW_OP_piece`、`DW_OP_bit_piece`）尚未覆盖。
- 位于寄存器中的变量不支持 `set`（返回"暂不支持"），需要编译器把变量 spill 到栈。
- MSVC 的 PDB 调试信息不支持；Windows 走 PE 内嵌 DWARF（MinGW `-g`）。
- 多线程程序仅跟踪当前线程，未实现线程切换。
