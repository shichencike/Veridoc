/*
 * docs.c - 精确的内建文档
 *
 * 每条命令的记录包含：摘要、用法、详细说明与示例。
 * "文档精确" 是 Veridoc 的核心原则之一，因此这里的信息与实际实现逐一对应。
 */
#include "docs.h"

#include <stdio.h>
#include <string.h>

static const vd_doc_t g_docs[] = {
    {
        "load",
        "加载可执行文件并解析符号与调试信息",
        "load <可执行文件>",
        "读取 ELF 文件，解析符号表（函数名->地址）和 DWARF 行号表（地址->源码行）。"
        "必须在 run 之前调用。建议编译时带 -g -O0 以获得完整调试信息。",
        "veridoc> load ./examples/demo"
    },
    {
        "run",
        "启动被调试程序",
        "run [参数...]",
        "通过 fork + PTRACE_TRACEME 创建子进程并执行目标程序，停在程序入口处。"
        "此命令会先恢复先前设置的断点字节到进程内存。",
        "veridoc> run"
    },
    {
        "trace",
        "把进程执行路径记录到文件",
        "trace on <文件> | trace off",
        "每停一次写一行：序号、相对时间(毫秒)、线程、事件、地址、函数与源码行。"
        "run / continue / step / next / stepi / nexti / finish / attach 都会记录，"
        "事后看文件就是一条完整的执行路径，可用于复现问题和定位崩溃前的最后几行。"
        "每行写入后立即 flush，被调试进程崩溃也不会丢掉最后几条。"
        "省略文件名时写入 veridoc-trace.log。",
        "veridoc> trace on run.log\nveridoc> run\nveridoc> continue\nveridoc> trace off"
    },
    {
        "source",
        "从脚本重放调试命令",
        "source <脚本文件>",
        "逐行执行文件里的命令，执行前会回显。空行与 # 开头的注释被跳过，"
        "遇到 quit 提前结束（只结束脚本，不会退出调试器）。"
        "配合 trace 使用：trace 记录程序走过哪里，source 记录你敲了什么，"
        "两者合起来就能完整复现一次调试过程。",
        "veridoc> source fix-bug.vd"
    },
    {
        "attach",
        "附加到正在运行的进程",
        "attach <pid>",
        "接管一个已经启动的进程，不必从入口重新运行。会先按进程映像路径"
        "（Linux: /proc/<pid>/exe；Windows: QueryFullProcessImageName）加载符号，"
        "因此附加后同样能看函数名、源码行和变量。"
        "Windows 下需要以管理员运行才能启用 SeDebugPrivilege，否则只能附加"
        "同用户且未被保护的进程；受保护进程（PPL，如 lsass）即使管理员也打不开。"
        "attach 的进程在调试器退出时只解除附加、不会被杀掉。",
        "veridoc> attach 12345\nveridoc> where\nveridoc> p counter"
    },
    {
        "detach",
        "解除附加，放进程继续运行",
        "detach",
        "先把所有软件断点的原字节写回，再解除附加，目标进程继续独立运行。"
        "若不写回原字节，进程恢复后会执行到 0xCC 而崩溃。"
        "quit 时对 attach 接入的进程会自动执行同样的清理。",
        "veridoc> detach"
    },
    {
        "break",
        "设置断点",
        "break <函数名|0x地址|文件:行号> [if <条件表达式>]",
        "在指定位置插入 INT3（0xCC）软件断点。支持三种定位方式："
        "函数名（需符号表）、十六进制地址、文件:行号（需 DWARF）。"
        "断点命中时自动恢复原指令字节并将指令指针回退。"
        "带 if 时为条件断点：仅当条件在命中处求值为真才停下，"
        "否则单步越过并继续运行；条件支持 +-*/%、== != < > <= >=、&& || !、"
        "括号、整/浮点字面量以及当前帧变量（含 . / -> / [i] 路径）。",
        "veridoc> break factorial\nveridoc> break demo.c:8 if n > 3 && n % 2 == 0"
    },
    {
        "info break",
        "列出所有断点",
        "info break",
        "显示每个断点的编号、地址、位置描述、命中次数、条件表达式和启用状态。",
        "veridoc> info break"
    },
    {
        "delete",
        "删除断点或监视点",
        "delete <编号> | delete watch <编号>",
        "按 info break 显示的编号删除断点，并恢复目标地址处的原始指令字节；"
        "用 delete watch 按 info watch 的编号删除监视点。",
        "veridoc> delete 1\nveridoc> delete watch 2"
    },
    {
        "jump",
        "把 PC 跳到指定位置（不重启进程）",
        "jump <函数名|文件:行号|0x地址>",
        "改写当前线程的 rip，让执行流从新位置继续。只动 rip，不改栈和其他"
        "寄存器，所以目标位置必须与当前栈状态自洽——同一函数内往回跳最安全。"
        "典型用法：用 set 改掉判断条件后跳回分支点重跑，或从出错分支跳回正常路径。",
        "veridoc> jump demo.c:42\nveridoc> jump main"
    },
    {
        "condition",
        "修改已有断点的条件",
        "condition <断点编号> [表达式]",
        "给已经存在（或曾经命中过）的断点换条件，不必先 delete 再 break。"
        "省略表达式表示清除条件，断点恢复为无条件命中。"
        "条件在命中处用当前帧的寄存器求值，因此可以引用局部变量、"
        "全局变量与寄存器。",
        "veridoc> condition 2 i == 5\nveridoc> condition 2"
    },
    {
        "ignore",
        "忽略断点接下来的若干次命中",
        "ignore <断点编号> <次数>",
        "让断点在接下来的 N 次命中时静默跳过，不打印、也不求条件，"
        "第 N+1 次才真正停下。典型用途是跳过循环前几轮，"
        "比如 `ignore 1 100` 直接看第 101 次迭代。次数为 0 表示取消忽略。",
        "veridoc> ignore 1 100"
    },
    {
        "enable",
        "启用断点",
        "enable <编号...|all>",
        "重新启用被 disable 的断点：把 int3 写回目标内存。"
        "支持一次给多个编号，all 表示全部启用。",
        "veridoc> enable 2 3\nveridoc> enable all"
    },
    {
        "disable",
        "禁用断点（保留定义）",
        "disable <编号...|all>",
        "暂时停用断点：把原始指令字节写回，程序不再在该处停下，"
        "但断点定义连同条件、忽略次数都保留，随时可以 enable 回来。"
        "这比 delete 更适合「先跳过这段观察别处」的场景。",
        "veridoc> disable 1\nveridoc> disable all"
    },
    {
        "display",
        "每次停下自动打印表达式",
        "display [表达式]",
        "把表达式加入自动显示列表，之后每次程序停下都会打印一次。"
        "不带参数时列出当前所有自动显示项。等价于在每次停止后手动 print，"
        "适合盯着循环里的几个关键变量。",
        "veridoc> display i\nveridoc> display counter + 1"
    },
    {
        "undisplay",
        "移除自动显示项",
        "undisplay <编号|all>",
        "按 display 列出的编号移除自动显示项，all 表示全部清除。",
        "veridoc> undisplay 1\nveridoc> undisplay all"
    },
    {
        "watch",
        "设置写监视点（数据断点）",
        "watch <变量|表达式>",
        "当指定变量或路径被写入时停下。基于 x86 调试寄存器 DR0-DR3，"
        "表达式语法与 print 相同（支持 n、p.x、arr[i]、v[i] 等），"
        "最多同时设置 4 个。位于寄存器中的变量无内存地址，不能监视。",
        "veridoc> watch total\nveridoc> watch nums[2]"
    },
    {
        "rwatch",
        "设置读监视点",
        "rwatch <变量|表达式>",
        "当指定变量或路径被读取时停下。注意：x86 调试寄存器不支持纯读触发，"
        "实际按读写监视生效。",
        "veridoc> rwatch total"
    },
    {
        "awatch",
        "设置读写监视点",
        "awatch <变量|表达式>",
        "当指定变量或路径被读取或写入时停下，语法与 watch 相同。",
        "veridoc> awatch total"
    },
    {
        "info threads",
        "列出所有线程",
        "info threads",
        "显示每个线程的编号、系统线程 ID、运行/停止状态与当前位置。"
        "带 * 的是当前焦点线程，其它命令（print / backtrace / step 等）都作用于它。"
        "多线程下断点命中时，Veridoc 会暂停所有线程（all-stop），命中的线程自动成为焦点。",
        "veridoc> info threads\nveridoc> thread 2"
    },
    {
        "thread",
        "切换当前线程",
        "thread <编号>",
        "按 info threads 的编号切换焦点线程，切换后 print / backtrace / list 都针对该线程。"
        "只能切换到处于停止状态的线程。",
        "veridoc> info threads\nveridoc> thread 2\nveridoc> backtrace"
    },
    {
        "info watch",
        "列出所有监视点",
        "info watch",
        "显示每个监视点的编号、地址、监视宽度、类型、表达式、命中次数与占用的调试寄存器。",
        "veridoc> info watch"
    },
    {
        "catch",
        "捕获信号（信号断点）",
        "catch <信号名|编号>",
        "当被调试进程收到指定信号时停下，便于在崩溃现场检查调用栈与变量。"
        "信号名大小写不敏感，可省略 SIG 前缀（如 catch SIGSEGV、catch segv、catch 11）。"
        "常见：SIGSEGV(11) 非法内存访问、SIGFPE(8) 算术异常、SIGABRT(6) 异常终止。"
        "SIGTRAP 由断点机制专用，不可捕获。"
        "注意：没有设置捕获点时，信号同样会先让程序停下并报告位置（信号第一次到达"
        "调试器时必然暴露），只是不会计入 info catch 的命中次数。",
        "veridoc> catch SIGSEGV\nveridoc> run\nveridoc> backtrace"
    },
    {
        "info catch",
        "列出所有捕获点",
        "info catch",
        "显示每个捕获点的编号、信号名、编号值与命中次数。",
        "veridoc> info catch"
    },
    {
        "continue",
        "继续运行到下一个断点或程序结束",
        "continue",
        "让被调试进程继续执行。若当前停在断点处，会先单步越过该断点再继续，"
        "以避免重复命中。"
        "若当前停在信号现场：装了处理器的信号（如 raise(SIGALRM) 触发的 SIGALRM）"
        "会被交还给程序，继续后处理器照常运行；没有处理器的信号（如 SIGSEGV）"
        "继续后按默认动作终止进程，因此请先 backtrace / print 看清现场。",
        "veridoc> continue"
    },
    {
        "step",
        "源码级单步进入（下一行）",
        "step",
        "执行到下一行源码后停下；若这一行包含函数调用，会进入被调函数内部。"
        "实现方式是重复指令级单步直到 DWARF 行号变化；无行号信息时自动退化为单条指令。"
        "需要逐条指令精确控制时用 stepi。",
        "veridoc> step"
    },
    {
        "next",
        "源码级单步跳过（下一行）",
        "next",
        "执行到下一行源码后停下，遇到函数调用时整体跳过，不进入被调函数。"
        "无行号信息时退化为单条指令（遇 call 仍会跳过）。",
        "veridoc> next"
    },
    {
        "stepi",
        "指令级单步进入",
        "stepi",
        "只执行一条机器指令后停下，按反汇编粒度前进，不受源码行影响。"
        "适合与 disasm 配合做汇编级调试。",
        "veridoc> stepi"
    },
    {
        "nexti",
        "指令级单步跳过",
        "nexti",
        "执行一条机器指令；若当前指令是 call，则在返回地址处放临时断点并运行到调用返回，"
        "不进入被调函数。",
        "veridoc> nexti"
    },
    {
        "tbreak",
        "设置一次性断点",
        "tbreak <函数名|0x地址|文件:行号>",
        "与 break 相同，但命中一次后自动删除，适合只关心第一次命中的场景。"
        "在 info break 中状态显示为“一次性”。",
        "veridoc> tbreak main\nveridoc> tbreak demo.c:20"
    },
    {
        "until",
        "运行到当前行之后（跳出循环）",
        "until [行号|文件:行号|函数名]",
        "不带参数时，在当前函数内运行到行号大于当前行的下一条语句，用于一步跳出循环；"
        "若当前已是函数最后一行则等价于 finish。带参数时运行到指定位置（内部用一次性断点实现）。",
        "veridoc> until\nveridoc> until demo.c:30"
    },
    {
        "finish",
        "运行到当前函数返回",
        "finish",
        "在当前函数的返回地址处设置临时断点并继续，停在函数返回之后。",
        "veridoc> finish"
    },
    {
        "backtrace",
        "查看调用栈",
        "backtrace",
        "基于帧指针链（rbp）回溯调用栈，显示每层的层级、指令地址、"
        "函数名（来自符号表）和源码位置（来自 DWARF）。当前选中的帧用 => 标记。",
        "veridoc> backtrace"
    },
    {
        "frame",
        "选择当前栈帧",
        "frame [编号]",
        "选择调用栈中的当前帧，编号与 backtrace 显示一致，0 表示栈顶。"
        "不带参数时只显示当前帧编号。print 求值局部变量/寄存器时会使用当前帧上下文。",
        "veridoc> frame 1\nveridoc> print n"
    },
    {
        "up",
        "移动到上层调用帧",
        "up",
        "把当前帧向上（调用者方向）移动一层，等价于 frame <当前帧+1>。",
        "veridoc> up"
    },
    {
        "down",
        "移动到下层被调用帧",
        "down",
        "把当前帧向下（被调用者方向）移动一层，最内层为 frame 0。",
        "veridoc> down"
    },
    {
        "info registers",
        "查看寄存器（regs 的正式写法）",
        "info registers | info reg | regs",
        "显示当前时刻所有通用寄存器的值（十六进制），含 rip/rsp/rbp/fs_base 等。"
        "与 regs 完全等价，也可用 print rax / print $rax 单独求值某个寄存器。",
        "veridoc> info registers\nveridoc> regs\nveridoc> p $rax"
    },
    {
        "regs",
        "查看寄存器",
        "regs",
        "显示当前时刻所有通用寄存器的值（十六进制），含 rip/rsp/rbp 等。",
        "veridoc> regs"
    },
    {
        "disasm",
        "反汇编当前位置",
        "disasm [字节数]",
        "从当前指令指针（rip）开始反汇编若干字节，使用 Capstone 统一反汇编引擎。"
        "默认 32 字节。",
        "veridoc> disasm 48"
    },
    {
        "print",
        "求值表达式与局部变量",
        "print <表达式>",
        "求值四类表达式：(1) 十六进制常量；(2) 当前帧上下文中的通用寄存器名（rax/rbx/...）；"
        "(3) 当前选中栈帧的局部变量/参数——通过 DWARF location 表达式精确定位，"
        "结合 CFI 计算 CFA，支持 fbreg/regN/bregN/addr 及常见算术操作，"
        "并按变量类型（有符号/无符号/浮点/指针）格式化；"
        "结构体/类变量显示为聚合摘要 {x = 3, y = 7}，可用 obj.field / obj.sub.field 访问成员，"
        "指针用 ptr->field，成员函数用 this->field；"
        "数组显示为 [10, 20, 30, 40]，可用 arr[i]、obj.arr[i]、arr[i].field 与指针 p[i] 访问元素；"
        "C++ 标准库容器 std::vector<T> 显示为 [10, 20, 30]，元素个数运行时由内部指针差算出，"
        "支持 v[i] 与 v[i].field（含 vector<double>、vector<struct> 与空 vector）；"
        "std::string 显示为带引号的 \"text\"，自动区分 SSO 短串与堆分配长串，"
        "支持 s[i] 字符索引，vector<string> 也能逐元素展开；"
        "std::map<K,V> 中序遍历红黑树显示为 {k1 => v1, k2 => v2}，键有序；"
        "位域按 DWARF bit_size/bit_offset 提取，有符号位域正确符号扩展；"
        "(4) 函数/符号地址。局部变量需可执行文件带 -g 调试信息。",
        "veridoc> print rax\nveridoc> print n\nveridoc> print p\nveridoc> print nums[2]\nveridoc> print pts[1].x\nveridoc> print v\nveridoc> print v[1]\nveridoc> print items[0].weight\nveridoc> print s\nveridoc> print s[0]\nveridoc> print m\nveridoc> print f.d\nveridoc> print this->value_\nveridoc> print factorial"
    },
    {
        "info frame",
        "显示当前选中帧的详细信息",
        "info frame",
        "展开当前帧的返回/指令地址、帧基址（rbp）、栈指针（rsp）与源码位置；"
        "停在第 0 帧时还会附带实时的 rip/rsp/rbp。backtrace 只给一行摘要，"
        "想看具体的栈边界和保存的返回地址时用它。",
        "veridoc> info frame\nveridoc> up\nveridoc> info frame"
    },
    {
        "info locals",
        "列出当前帧的全部局部变量",
        "info locals",
        "列出当前选中栈帧中所有在作用域内可见的局部变量与参数，"
        "按 DWARF location 表达式求值并显示其当前值。"
        "配合 frame/up/down 可查看任意调用帧的变量。需可执行文件带 -g 调试信息。",
        "veridoc> info locals\nveridoc> up\nveridoc> info locals"
    },
    {
        "set",
        "修改当前帧的局部变量",
        "set <变量> = <值>",
        "在当前选中栈帧中按 DWARF location 定位变量并写入被调试进程内存。"
        "值支持十进制、0x 前缀十六进制、负数与浮点数；浮点变量按 IEEE-754 编码。"
        "等号两侧允许空白。支持 obj.field / obj.sub.field、ptr->field、this->field、arr[i]、v[i]、s[i] 与位域成员的写入"
        "（位域采用读-改-写，不影响相邻位）。位于寄存器中的标量变量暂不支持写入。",
        "veridoc> set n = 10\nveridoc> set result = 0x2a\nveridoc> set x = -3.5\nveridoc> set p.x = 42\nveridoc> set nums[2] = 99\nveridoc> set v[1] = 99\nveridoc> set s[0] = 72\nveridoc> set this->value_ = 9"
    },
    {
        "x",
        "查看原始内存",
        "x <地址|寄存器> [字节数]",
        "从被调试进程读取内存并以十六进制+ASCII形式显示，每行16字节。"
        "地址支持 0x 十六进制、十进制、寄存器名与符号名，可带 +/- 偏移"
        "（如 x rsp 64、x $rbp-16 32、x main+8 16）；"
        "末尾纯数字才作为字节数，字节数默认64，最大4096。需程序处于运行状态。",
        "veridoc> x rsp 64\nveridoc> x $rbp-16 32\nveridoc> x main+8 16\nveridoc> x 0x7ffd1234 32"
    },
    {
        "list",
        "查看源码",
        "list [行号|文件:行号|函数名|+|-]",
        "列出源码，默认以当前执行位置为中心显示上下各 5 行，当前行用 => 标记。"
        "带参数时：纯数字定位到当前文件该行；文件:行号定位到指定文件；函数名定位到函数体第一行；"
        "+ / - 向后 / 向前翻页。需要可读的源文件（编译时用 -g 且源文件仍在原路径）。",
        "veridoc> list\nveridoc> list 42\nveridoc> list crash_demo.c:16\nveridoc> list crash_here\nveridoc> list +"
    },
    {
        "where",
        "查看当前停止位置",
        "where",
        "显示当前指令地址、所属函数及对应的源码文件与行号。",
        "veridoc> where"
    },
    {
        "debug",
        "在目标进程里调用一个函数并取回返回值",
        "debug <函数名|0x地址> [整数参数 ...]",
        "让被调试进程自己执行一次指定函数，最多 4 个整数参数，返回后打印返回值。"
        "做的事情和 inject 一样：写一小段调用桩到目标进程，改 rip/rsp 跳过去，"
        "命中桩尾的 int3 后读回 rax，再把寄存器与栈还原——所以调用结束后现场是干净的，"
        "可以接着 continue / step。适合用来复现“某函数在参数 X 下返回什么”，"
        "或者手工触发一个只在该进程里才有效的内部函数。"
        "参数按整数解析（支持 0x 前缀），函数名走符号表，也可直接给运行时地址。"
        "函数若崩溃会把调试器带到崩溃现场，这正是可复现性想要的效果。",
        "veridoc> debug factorial 5\nveridoc> debug 0x4011a0 1 2 3"
    },
    {
        "inject",
        "把 DLL / .so 注入到正在调试的进程",
        "inject <DLL 或 .so 的绝对路径>",
        "在当前线程上借道执行装载函数：把一小段桩代码写进目标进程（Windows 用 VirtualAllocEx，"
        "Linux 用远程 mmap 取 RWX 页），改好 rip/rsp 让它跑一次 LoadLibraryW / dlopen，"
        "命中桩尾的 int3 后读回返回值（模块句柄），再把寄存器与栈完整还原。"
        "全程不创建远程线程，因此不依赖 CreateRemoteThread，也不需要目标进程配合。"
        "寄存器、栈指针与原先的断点状态在注入后都会恢复，可以接着 continue / step。"
        "路径必须是目标进程能看到的绝对路径（相对路径按目标的当前目录解析）。"
        "返回 0 表示装载函数失败，通常是路径不存在、位数不匹配或依赖缺失。"
        "Windows 下需要管理员权限才能对其它用户的进程分配内存。",
        "veridoc> inject C:\\tools\\hook.dll\nveridoc> inject /tmp/hook.so\nveridoc> continue"
    },
    {
        "help",
        "查看命令文档",
        "help [命令名]",
        "不带参数时列出所有命令；带命令名时显示该命令的完整文档（用法、说明、示例）。",
        "veridoc> help break"
    },
    {
        "quit",
        "退出调试器",
        "quit",
        "退出 Veridoc。从 run 启动的目标会被终止；"
        "通过 attach 接入的目标只执行 detach（先写回断点原字节），不会被杀。",
        "veridoc> quit"
    },
};

static const int g_doc_count = sizeof(g_docs) / sizeof(g_docs[0]);

const vd_doc_t *vd_doc_find(const char *name)
{
    if (!name) return NULL;
    for (int i = 0; i < g_doc_count; ++i)
        if (strcmp(g_docs[i].name, name) == 0) return &g_docs[i];
    return NULL;
}

const vd_doc_t *vd_doc_all(void) { return g_docs; }

void vd_doc_list(void)
{
    printf("可用命令（help <命令> 查看详细文档）:\n");
    printf("%-12s %s\n", "命令", "摘要");
    printf("%-12s %s\n", "------------", "----------------------------------------");
    for (int i = 0; i < g_doc_count; ++i)
        printf("%-12s %s\n", g_docs[i].name, g_docs[i].summary);
}

void vd_doc_show(const char *name)
{
    const vd_doc_t *d = vd_doc_find(name);
    if (!d) {
        printf("未找到命令 '%s' 的文档。输入 help 查看所有命令。\n", name);
        return;
    }
    printf("\n");
    printf("命令: %s\n", d->name);
    printf("摘要: %s\n", d->summary);
    printf("用法: %s\n", d->usage);
    printf("\n说明:\n  %s\n", d->desc);

    /* 示例里用 \n 分隔多条命令，逐行缩进输出（直接打印会把转义显示出来） */
    printf("\n示例:\n");
    const char *p = d->example;
    while (*p) {
        const char *nl = strchr(p, '\n');
        int len = nl ? (int)(nl - p) : (int)strlen(p);
        printf("  %.*s\n", len, p);
        if (!nl) break;
        p = nl + 1;
    }
    printf("\n");
}
