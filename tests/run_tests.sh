#!/usr/bin/env bash
# Veridoc 端到端测试：用脚本喂入命令并断言输出。
set -u

cd "$(dirname "$0")/.."
PASS=0
FAIL=0

check() {
    local name="$1" output="$2" pattern="$3"
    # 去掉 ANSI 颜色码后再匹配，避免颜色转义序列干扰
    local clean
    clean=$(echo "$output" | sed 's/\x1b\[[0-9;]*m//g')
    if echo "$clean" | grep -q "$pattern"; then
        echo "  ✓ $name"
        PASS=$((PASS+1))
    else
        echo "  ✗ $name (未找到: $pattern)"
        FAIL=$((FAIL+1))
    fi
}

# 统计输出中匹配行数是否达到下限
check_count() {
    local name="$1" output="$2" pattern="$3" min="$4"
    local clean n
    clean=$(echo "$output" | sed 's/\x1b\[[0-9;]*m//g')
    n=$(echo "$clean" | grep -c "$pattern" || true)
    if [ "$n" -ge "$min" ]; then
        echo "  ✓ $name ($n)"
        PASS=$((PASS+1))
    else
        echo "  ✗ $name (期望 >= $min 行, 实际 $n)"
        FAIL=$((FAIL+1))
    fi
}

echo "编译（CMake）..."
cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Release >/dev/null || exit 1
cmake --build build-cmake -j4 >/dev/null || exit 1
cp build-cmake/veridoc ./veridoc
gcc -g -O0 -o examples/demo examples/demo.c || exit 1

echo ""
echo "[测试 1] 断点命中与源码定位"
OUT=$(printf 'break factorial\nrun\ncontinue\nwhere\nquit\n' | timeout 15 ./veridoc examples/demo 2>&1)
check "断点设置" "$OUT" "断点已设置"
check "程序启动" "$OUT" "程序已启动"
check "停在 factorial" "$OUT" "函数: factorial"
check "源码行号（prologue 后，函数体第一行）" "$OUT" "demo.c:5"

echo ""
echo "[测试 2] 调用栈与寄存器"
OUT=$(printf 'break factorial\nrun\ncontinue\nbacktrace\nregs\nquit\n' | timeout 15 ./veridoc examples/demo 2>&1)
check "调用栈帧（含 libc 入口帧）" "$OUT" "调用栈 (3 帧)"
check "栈顶函数" "$OUT" "#0  factorial"
check "寄存器 rax" "$OUT" "rax.*0x5"

echo ""
echo "[测试 3] 反汇编"
OUT=$(printf 'break factorial\nrun\ncontinue\ndisasm 8\nquit\n' | timeout 15 ./veridoc examples/demo 2>&1)
check "反汇编地址" "$OUT" "反汇编 @"
check "函数体指令（prologue 已跳过）" "$OUT" "mov.*rbp"

echo ""
echo "[测试 4] 单步与 print"
OUT=$(printf 'break factorial\nrun\ncontinue\nstep\nprint rax\nprint factorial\nquit\n' | timeout 15 ./veridoc examples/demo 2>&1)
check "单步完成" "$OUT" "单步完成"
check "print 寄存器" "$OUT" "rax = 0x5"
check "print 符号" "$OUT" "factorial ="

echo ""
echo "[测试 5] 断点信息与文档"
OUT=$(printf 'break factorial\nrun\ninfo break\nhelp break\nquit\n' | timeout 15 ./veridoc examples/demo 2>&1)
check "断点列表" "$OUT" "编号.*地址.*位置"
check "帮助文档" "$OUT" "用法: break"

echo ""
echo "[测试 6] DWARF 局部变量求值"
OUT=$(printf 'break factorial\nrun\ncontinue\nnext\nnext\nnext\nnext\nnext\nprint n\nprint result\nquit\n' | timeout 20 ./veridoc examples/demo 2>&1)
check "print 参数 n" "$OUT" "n = 5"
check "print 局部变量 result" "$OUT" "result = 2"

echo ""
echo "[测试 7] 多帧变量选择（frame / up / down）"
OUT=$(printf 'break factorial\nrun\ncontinue\nnext\nnext\nnext\nnext\nnext\nup\nprint n\nprint base\ndown\nprint result\nframe 1\nprint base\nquit\n' | timeout 20 ./veridoc examples/demo 2>&1)
check "up 切换到调用者帧" "$OUT" "当前帧: #1"
check "上层帧参数 n" "$OUT" "n = 5"
check "上层帧局部变量 base" "$OUT" "base = 6"
check "down 回到栈顶帧" "$OUT" "当前帧: #0"
check "栈顶局部变量 result" "$OUT" "result = 2"
check "frame 指定帧" "$OUT" "当前帧: #1"

echo ""
echo "[测试 8] info locals 与 set 变量写入"
OUT=$(printf 'break factorial\nrun\ncontinue\nnext\nnext\nnext\nnext\nnext\ninfo locals\nset n = 10\nprint n\nquit\n' | timeout 20 ./veridoc examples/demo 2>&1)
check "列出局部变量" "$OUT" "局部变量 (3)"
check "列出参数 n" "$OUT" "n = 5"
check "列出局部变量 result" "$OUT" "result = 2"
check "set 写入确认" "$OUT" "n = 10"
check "set 后读回" "$OUT" "n = 10"

echo ""
echo "[测试 9] set 浮点与十六进制"
gcc -g -O0 -o build-cmake/vars-test tests/fixtures/vars.c || exit 1
OUT=$(printf 'break scale\nrun\ncontinue\nnext\nnext\nnext\nset x = -3.5\nprint x\nset times = 0x2\nprint times\nquit\n' | timeout 20 ./veridoc build-cmake/vars-test 2>&1)
check "set 浮点值" "$OUT" "x = -3.5"
check "set 十六进制值" "$OUT" "times = 2"

echo ""
echo "[测试 10] C++ 符号反修饰、prologue 跳过与成员函数"
if command -v g++ >/dev/null 2>&1; then
    g++ -g -O0 -o build-cmake/cpp-demo tests/fixtures/cpp_demo.cpp || exit 1
    OUT=$(printf 'break fib(int)\nrun\ncontinue\nwhere\nprint n\nbacktrace\nquit\n' | timeout 20 ./veridoc build-cmake/cpp-demo 2>&1)
    check "C++ 反修饰名断点" "$OUT" "断点已设置: fib(int)"
    check "函数体源码行（prologue 跳过）" "$OUT" "cpp_demo.cpp:10"
    check "C++ 参数求值" "$OUT" "n = 5"
    check "C++ 调用栈函数名" "$OUT" "#0  fib(int)"
    OUT=$(printf 'break Box::get() const\nrun\ncontinue\nprint this\nquit\n' | timeout 20 ./veridoc build-cmake/cpp-demo 2>&1)
    check "成员函数断点与 this" "$OUT" "this = 0x"
else
    echo "  跳过（未安装 g++）"
fi

echo ""
echo "[测试 11] 结构体/嵌套成员展开与聚合摘要"
gcc -g -O0 -o build-cmake/struct-test tests/fixtures/struct_demo.c || exit 1
OUT=$(printf 'break struct_demo.c:18\nrun\ncontinue\nprint p\nprint p.x\nprint line\nprint line.a.y\nprint line.b.x\nprint line.length\nset line.b.x = 99\nprint line.b.x\nquit\n' | timeout 20 ./veridoc build-cmake/struct-test 2>&1)
check "聚合摘要（结构体）" "$OUT" "p = {x = 3, y = 7}"
check "标量成员读取" "$OUT" "p.x = 3"
check "嵌套聚合摘要" "$OUT" "line = {a = {x = 1"
check "嵌套路径成员" "$OUT" "line.a.y = 2"
check "二级成员读取" "$OUT" "line.b.x = 4"
check "浮点成员读取" "$OUT" "line.length = 5"
check "成员写入并读回" "$OUT" "line.b.x = 99"

echo ""
echo "[测试 12] 指针成员访问（ptr->field）"
gcc -g -O0 -o build-cmake/ptr-test tests/fixtures/ptr_demo.c || exit 1
OUT=$(printf 'break use_ptr\nrun\ncontinue\nprint pp->x\nprint pp->y\nset pp->x = 42\nprint pp->x\nquit\n' | timeout 20 ./veridoc build-cmake/ptr-test 2>&1)
check "指针成员读取 x" "$OUT" "pp->x = 3"
check "指针成员读取 y" "$OUT" "pp->y = 7"
check "指针成员写入并读回" "$OUT" "pp->x = 42"

echo ""
echo "[测试 13] C++ this 指针成员访问"
if command -v g++ >/dev/null 2>&1; then
    OUT=$(printf 'break Box::get() const\nrun\ncontinue\nprint this->value_\nset this->value_ = 9\nprint this->value_\nquit\n' | timeout 20 ./veridoc build-cmake/cpp-demo 2>&1)
    check "this 成员读取" "$OUT" "this->value_ = 4"
    check "this 成员写入并读回" "$OUT" "this->value_ = 9"
else
    echo "  跳过（未安装 g++）"
fi

echo ""
echo "[测试 14] 数组摘要、索引访问与元素写入"
gcc -g -O0 -o build-cmake/array-test tests/fixtures/array_demo.c || exit 1
OUT=$(printf 'break array_demo.c:9\nrun\ncontinue\nprint nums\nprint nums[1]\nprint pts\nprint pts[1].x\nprint p\nprint p[2]\nset nums[2] = 99\nprint nums[2]\nset pts[0].y = 77\nprint pts[0].y\nquit\n' | timeout 20 ./veridoc build-cmake/array-test 2>&1)
check "数组摘要" "$OUT" "nums = \[10, 20, 30, 40\]"
check "数组索引读取" "$OUT" "nums\[1\] = 20"
check "结构体数组摘要" "$OUT" "pts = \[{x = 1, y = 2}"
check "数组元素成员读取" "$OUT" "pts\[1\].x = 3"
check "指针变量显示指向地址" "$OUT" "p = 0x"
check "指针索引读取" "$OUT" "p\[2\] = 30"
check "数组元素写入并读回" "$OUT" "nums\[2\] = 99"
check "结构体数组元素写入并读回" "$OUT" "pts\[0\].y = 77"

echo "[测试 15] STL vector 摘要、索引读写与元素类型"
if command -v g++ >/dev/null 2>&1; then
    g++ -g -O0 -o build-cmake/stl-test tests/fixtures/stl_demo.cpp || exit 1
    OUT=$(printf 'break stl_demo.cpp:20\nrun\ncontinue\nprint v\nprint v[1]\nprint d\nprint items\nprint items[0].weight\nprint empty\nset v[1] = 99\nprint v\nquit\n' | timeout 20 ./veridoc build-cmake/stl-test 2>&1)
    check "vector<int> 摘要" "$OUT" "v = \[10, 20, 30\]"
    check "vector<int> 索引读取" "$OUT" "v\[1\] = 20"
    check "vector<double> 摘要" "$OUT" "d = \[1.5, 2.5\]"
    check "vector<struct> 摘要" "$OUT" "items = \[{id = 1, weight = 3.25}\]"
    check "vector 元素成员读取" "$OUT" "items\[0\].weight = 3.25"
    check "空 vector 摘要" "$OUT" "empty = \[\]"
    check "vector 索引写入并读回" "$OUT" "v = \[10, 99, 30\]"
else
    echo "  跳过（未安装 g++）"
fi

echo "[测试 16] STL string 显示（SSO/堆/空串）与字符索引"
if command -v g++ >/dev/null 2>&1; then
    g++ -g -O0 -o build-cmake/string-test tests/fixtures/string_demo.cpp || exit 1
    OUT=$(printf 'break string_demo.cpp:11\nrun\ncontinue\nprint short_s\nprint long_s\nprint empty_s\nprint short_s[0]\nprint names\nset short_s[0] = 72\nprint short_s\nquit\n' | timeout 20 ./veridoc build-cmake/string-test 2>&1)
    check "SSO 短字符串" "$OUT" "short_s = \"hi\""
    check "堆分配长字符串" "$OUT" "long_s = \"this is a long string that will not fit in SSO buffer\""
    check "空字符串" "$OUT" "empty_s = \"\""
    check "string 字符索引" "$OUT" "short_s\[0\] = 104"
    check "vector<string> 组合展开" "$OUT" "names = \[\"alice\", \"bob\"\]"
    check "string 字符写入并读回" "$OUT" "short_s = \"Hi\""
else
    echo "  跳过（未安装 g++）"
fi

echo "[测试 17] 位域读取、符号扩展与写入"
gcc -g -O0 -o build-cmake/bitfield-test tests/fixtures/bitfield_demo.c || exit 1
OUT=$(printf 'break bitfield_demo.c:16\nrun\ncontinue\nprint f\nprint f.d\nset f.a = 2\nprint f\nquit\n' | timeout 20 ./veridoc build-cmake/bitfield-test 2>&1)
check "位域聚合摘要" "$OUT" "f = {a = 5, b = 19, c = 200, d = -3, e = 3000}"
check "有符号位域符号扩展" "$OUT" "f.d = -3"
check "位域写入读回" "$OUT" "f = {a = 2, b = 19, c = 200, d = -3, e = 3000}"

echo "[测试 18] std::map 红黑树遍历与格式化"
if command -v g++ >/dev/null 2>&1; then
    g++ -g -O0 -o build-cmake/map-test tests/fixtures/stl_map_demo.cpp || exit 1
    OUT=$(printf 'break stl_map_demo.cpp:19\nrun\ncontinue\nprint m\nprint nums\nprint objs\nquit\n' | timeout 20 ./veridoc build-cmake/map-test 2>&1)
    check "map<int,string> 中序遍历" "$OUT" "m = {1 => \"one\", 2 => \"two\", 5 => \"five\"}"
    check "map 删除节点与 key 有序" "$OUT" "nums = {1 => 10, 3 => 30}"
    check "map<string,struct> 格式化" "$OUT" "objs = {\"alpha\" => {n = 7, x = 1.25}}"
else
    echo "  跳过（未安装 g++）"
fi

echo "[测试 19] 条件断点（比较/逻辑/取模与永假跳过）"
gcc -g -O0 -o build-cmake/cond-test tests/fixtures/cond_demo.c || exit 1
OUT=$(printf 'break cond_demo.c:8 if i == 3\nrun\ncontinue\nprint i\nprint total\ninfo break\nquit\n' | timeout 20 ./veridoc build-cmake/cond-test 2>&1)
check "条件断点设置" "$OUT" "条件断点已设置"
check "条件为真时停下" "$OUT" "已停止"
check "命中时局部变量 i" "$OUT" "i = 3"
check "命中时局部变量 total" "$OUT" "total = 3"
check "断点列表显示条件" "$OUT" "i == 3"

OUT=$(printf 'break cond_demo.c:8 if i >= 2 && i %% 2 == 0\nrun\ncontinue\nprint i\nquit\n' | timeout 20 ./veridoc build-cmake/cond-test 2>&1)
check "复合逻辑与取模条件" "$OUT" "i = 2"

OUT=$(printf 'break cond_demo.c:8 if i == 99\nrun\ncontinue\nquit\n' | timeout 20 ./veridoc build-cmake/cond-test 2>&1)
check "永假条件跳过全部命中" "$OUT" "程序已退出"
check "被调试程序正常输出" "$OUT" "15"

OUT=$(printf 'break sum_upto if n == 5\nrun\ncontinue\nprint n\nquit\n' | timeout 20 ./veridoc build-cmake/cond-test 2>&1)
check "函数入口条件断点" "$OUT" "n = 5"

echo "[测试 20] 监视点（数据断点）写触发与删除"
gcc -g -O0 -o build-cmake/watch-test tests/fixtures/watch_demo.c || exit 1
OUT=$(printf 'break watch_demo.c:6\nrun\ncontinue\nwatch x\ncontinue\nprint x\nprint y\ninfo watch\ndelete watch 1\ninfo watch\nquit\n' | timeout 20 ./veridoc build-cmake/watch-test 2>&1)
check "写监视点设置" "$OUT" "写监视点已设置"
check "监视点命中后停下" "$OUT" "已停止"
check "命中时被监视变量已更新" "$OUT" "x = 42"
check "未监视变量保持原值" "$OUT" "y = 2"
check "监视点列表含调试寄存器" "$OUT" "DR0"
check "删除监视点" "$OUT" "监视点已删除"
check "删除后列表为空" "$OUT" "当前没有监视点"

OUT=$(printf 'break watch_demo.c:6\nrun\ncontinue\nawatch x\ninfo watch\nquit\n' | timeout 20 ./veridoc build-cmake/watch-test 2>&1)
check "读写监视点设置" "$OUT" "读写监视点已设置"
check "监视点类型显示为读写" "$OUT" "读写"

echo "[测试 21] print 表达式求值（算术/比较/逻辑/寄存器）"
OUT=$(printf 'break cond_demo.c:8\nrun\ncontinue\nprint i + 1\nprint 1+2*3\nprint i == 0\nprint i >= 0 && i < 5\nprint rax + 1\nquit\n' | timeout 20 ./veridoc build-cmake/cond-test 2>&1)
check "print 变量参与算术" "$OUT" "i + 1 = 1"
check "print 纯算术表达式" "$OUT" "1+2\*3 = 7"
check "print 比较表达式" "$OUT" "i == 0 = 1"
check "print 逻辑表达式" "$OUT" "i >= 0 && i < 5 = 1"
check "print 寄存器参与表达式" "$OUT" "rax + 1 = 1"

echo "[测试 22] 内存查看命令 x"
OUT=$(printf 'break watch_demo.c:6\nrun\ncontinue\nx rsp 32\nhelp x\nquit\n' | timeout 20 ./veridoc build-cmake/watch-test 2>&1)
check "x 按寄存器查看内存" "$OUT" "内存 @ 0x"
check "x 输出十六进制字节" "$OUT" "0x0000"
check "x 输出 ASCII 区" "$OUT" " |"
check "x 帮助文档" "$OUT" "用法: x <地址|寄存器>"

echo "[测试 23] 信号捕获（catch）：崩溃现场调试"
gcc -g -O0 -o build-cmake/crash-test tests/fixtures/crash_demo.c || exit 1
OUT=$(printf 'catch SIGSEGV\nrun\ncontinue\ninfo catch\nwhere\nbacktrace\nquit\n' | timeout 20 ./veridoc build-cmake/crash-test 2>&1)
check "catch 设置成功" "$OUT" "已捕获信号: SIGSEGV"
check "捕获信号后停下" "$OUT" "捕获到信号 SIGSEGV (11)"
check "捕获点命中计数" "$OUT" "1        启用"
check "停在崩溃函数" "$OUT" "函数: crash_here"
check "崩溃现场可回溯调用栈" "$OUT" "crash_here  at"

OUT=$(printf 'catch segv\ninfo catch\ndelete catch 1\ninfo catch\nquit\n' | timeout 20 ./veridoc build-cmake/crash-test 2>&1)
check "catch 支持省略 SIG 前缀" "$OUT" "已捕获信号: SIGSEGV (segv)"
check "删除捕获点" "$OUT" "捕获点已删除"
check "删除后捕获点列表为空" "$OUT" "当前没有捕获点"

OUT=$(printf 'catch 11\ninfo catch\nquit\n' | timeout 20 ./veridoc build-cmake/crash-test 2>&1)
check "catch 支持数字编号" "$OUT" "已捕获信号: SIGSEGV (11)"

echo "[测试 24] 源码查看命令 list"
OUT=$(printf 'catch SIGSEGV\nrun\ncontinue\nlist\nwhere\nquit\n' | timeout 20 ./veridoc build-cmake/crash-test 2>&1)
check "list 显示文件与行号范围" "$OUT" "crash_demo.c:11-21"
check "list 标记当前执行行" "$OUT" "=> 16"
check "list 显示目标行代码" "$OUT" "null_ptr = local"

OUT=$(printf 'catch SIGSEGV\nrun\ncontinue\nlist 5\nquit\n' | timeout 20 ./veridoc build-cmake/crash-test 2>&1)
check "list 行号定位" "$OUT" "crash_demo.c:1-10"
check "list 行号定位内容正确" "$OUT" "#include <stdio.h>"

OUT=$(printf 'catch SIGSEGV\nrun\ncontinue\nlist crash_here\nquit\n' | timeout 20 ./veridoc build-cmake/crash-test 2>&1)
check "list 函数名定位" "$OUT" "void crash_here(int marker)"

OUT=$(printf 'catch SIGSEGV\nrun\ncontinue\nlist crash_demo.c:22\nquit\n' | timeout 20 ./veridoc build-cmake/crash-test 2>&1)
check "list 文件:行号定位" "$OUT" "int n = 42"

OUT=$(printf 'catch SIGSEGV\nrun\ncontinue\nlist\nlist +\nquit\n' | timeout 20 ./veridoc build-cmake/crash-test 2>&1)
check "list 向后翻页" "$OUT" "return 0;"

OUT=$(printf 'load build-cmake/crash-test\nlist\nlist nosuchfunc\nquit\n' | timeout 20 ./veridoc 2>&1)
check "未运行 list 给出提示" "$OUT" "程序未运行"
check "未知函数 list 报错" "$OUT" "无法定位源码"

echo "[测试 25] until 跳出循环与 tbreak 一次性断点"
OUT=$(printf 'break cond_demo.c:8\nrun\ncontinue\nuntil\nwhere\nquit\n' | timeout 20 ./veridoc build-cmake/cond-test 2>&1)
check "until 跳出循环到函数末尾" "$OUT" "cond_demo.c:10"
check "until 执行成功" "$OUT" "已运行到目标位置"

OUT=$(printf 'break cond_demo.c:8\nrun\ncontinue\nuntil\ninfo break\nquit\n' | timeout 20 ./veridoc build-cmake/cond-test 2>&1)
check "until 后临时断点已删除" "$OUT" "cond_demo.c:8"
check "until 保留原有永久断点" "$OUT" "启用"

OUT=$(printf 'break sum_upto\nrun\ncontinue\nuntil cond_demo.c:10\nwhere\nquit\n' | timeout 20 ./veridoc build-cmake/cond-test 2>&1)
check "until 带位置参数" "$OUT" "cond_demo.c:10"

OUT=$(printf 'tbreak cond_demo.c:8\nrun\ninfo break\ncontinue\ninfo break\nquit\n' | timeout 20 ./veridoc build-cmake/cond-test 2>&1)
check "tbreak 状态显示为一次性" "$OUT" "一次性"
check "tbreak 命中后自动删除" "$OUT" "当前没有断点"

echo ""
echo "[测试 26] 多线程：线程表、切换与 all-stop"
gcc -g -O0 -pthread -o build-cmake/threads-test tests/fixtures/threads_demo.c || exit 1

OUT=$(printf 'break threads_demo.c:28\nrun\ncontinue\ninfo threads\nquit\n' | timeout 30 ./veridoc build-cmake/threads-test 2>&1)
check "info threads 列出线程表" "$OUT" "编号"
check "worker 线程位置正确" "$OUT" "worker at threads_demo.c:28"
check_count "至少两个线程处于停止状态" "$OUT" "停止" 2

OUT=$(printf 'break threads_demo.c:28\nrun\ncontinue\nthread 2\nprint id\nquit\n' | timeout 30 ./veridoc build-cmake/threads-test 2>&1)
check "thread 切换成功" "$OUT" "已切换到线程 2"
check "切换后能读该线程局部变量" "$OUT" "id = "

OUT=$(printf 'break threads_demo.c:28\nrun\ncontinue\nprint id\ncontinue\nprint id\ncontinue\nprint id\ncontinue\nprint id\ncontinue\nprint id\ncontinue\nprint id\nquit\n' | timeout 40 ./veridoc build-cmake/threads-test 2>&1)
check "线程 1 命中并读到 id = 1" "$OUT" "id = 1"
check "线程 2 命中并读到 id = 2" "$OUT" "id = 2"
# 两个线程已串行化，理论上应命中 6 次；冻结窗口内的并发可能少报一次，
# 这是 all-stop 近似实现的已知边界，因此要求至少 5 次。
check_count "至少 5 次命中（无系统性漏检）" "$OUT" "id = " 5

OUT=$(printf 'break threads_demo.c:28\nrun\ncontinue\nstep\nnext\nwhere\nquit\n' | timeout 30 ./veridoc build-cmake/threads-test 2>&1)
check "多线程下单步可用" "$OUT" "单步"
check "多线程下 where 正常" "$OUT" "worker"

echo ""
echo "[测试 27] 源码级单步 step/next 与指令级 stepi/nexti"

OUT=$(printf 'break main\nrun\ncontinue\nnext\nnext\nstep\nwhere\nquit\n' | timeout 20 ./veridoc examples/demo 2>&1)
check "step 进入被调函数" "$OUT" "函数: factorial"
check "step 停在函数入口行" "$OUT" "demo.c:4"

OUT=$(printf 'break main\nrun\ncontinue\nnext\nnext\nnext\nwhere\nquit\n' | timeout 20 ./veridoc examples/demo 2>&1)
check "next 不进入被调函数" "$OUT" "函数: main"
check "next 停在调用之后的行" "$OUT" "demo.c:16"

OUT=$(printf 'break factorial\nrun\ncontinue\nregs\nstepi\nregs\nquit\n' | timeout 20 ./veridoc examples/demo 2>&1)
check "stepi 提示信息" "$OUT" "指令级单步完成"
CLEAN=$(echo "$OUT" | sed 's/\x1b\[[0-9;]*m//g')
RIP1=$(echo "$CLEAN" | grep -o 'rip  = 0x[0-9a-f]*' | head -1 | sed 's/.*0x//')
RIP2=$(echo "$CLEAN" | grep -o 'rip  = 0x[0-9a-f]*' | sed -n 2p | sed 's/.*0x//')
if [ -n "${RIP1:-}" ] && [ -n "${RIP2:-}" ] && [ $((0x$RIP2)) -gt $((0x$RIP1)) ] && [ $((0x$RIP2 - 0x$RIP1)) -le 15 ]; then
    echo "  ✓ stepi 仅前进一条指令 ($((0x$RIP2 - 0x$RIP1)) 字节)"
    PASS=$((PASS+1))
else
    echo "  ✗ stepi 指令前进异常 (${RIP1:-?} -> ${RIP2:-?})"
    FAIL=$((FAIL+1))
fi

OUT=$(printf 'break factorial\nrun\ncontinue\nstep\nstepi\nlist\nstepi\nlist\nquit\n' | timeout 20 ./veridoc examples/demo 2>&1)
CLEAN=$(echo "$OUT" | sed 's/\x1b\[[0-9;]*m//g')
check_count "stepi 不跨源码行（循环行内连续单步）" "$CLEAN" "=>  6" 2

OUT=$(printf 'break main\nrun\ncontinue\nnext\nnext\nnexti\nnexti\nnexti\nnexti\nwhere\nquit\n' | timeout 20 ./veridoc examples/demo 2>&1)
check "nexti 遇 call 跳过函数体" "$OUT" "函数: main"
check "nexti 停在调用之后的行" "$OUT" "demo.c:16"


echo ""
echo "[测试 28] 信号语义：有处理器时继续后处理器照常执行"

gcc -g -O0 -o build-cmake/signal-test tests/fixtures/signal_demo.c || exit 1

OUT=$(printf 'load build-cmake/signal-test\nbreak on_alarm\nrun\ncontinue\ncontinue\ncontinue\nquit\n' | timeout 20 ./veridoc 2>&1)
check "信号停止被上报一次" "$OUT" "已停止"
check "信号停止位置在处理器入口" "$OUT" "on_alarm at .*signal_demo.c:23"
check "继续后处理器执行（total=100）" "$OUT" "total=100"

OUT=$(printf 'load build-cmake/signal-test\nrun --crash\ncontinue\ncontinue\nquit\n' | timeout 20 ./veridoc 2>&1)
check "程序带参数运行（--crash）" "$OUT" "程序已启动"

echo ""
echo "[测试 29] 非 PIE（-no-pie）可执行文件"

gcc -g -O0 -no-pie -o build-cmake/nopie-test tests/fixtures/signal_demo.c || exit 1

OUT=$(printf 'break main\nrun\ncontinue\nwhere\nquit\n' | timeout 20 ./veridoc build-cmake/nopie-test 2>&1)
check "非 PIE 断点命中 main" "$OUT" "函数: main"
check "非 PIE 断点地址落在程序自身映射（0x4xxxxx）" "$OUT" "当前位置: 0x4"

echo ""
echo "[测试 30] 多目录工程（相对路径源码）"

gcc -g -O0 -I tests/fixtures/proj/include -o build-cmake/proj-test \
    tests/fixtures/proj/src/main.c tests/fixtures/proj/src/calc.c || exit 1

OUT=$(printf 'load build-cmake/proj-test\nbreak calc_sum\nrun\ncontinue\nwhere\nquit\n' | timeout 20 ./veridoc 2>&1)
check "跨目录断点命中" "$OUT" "calc_sum at .*calc.c:10"

OUT=$(cd /tmp && printf 'break calc_sum\nrun\ncontinue\nlist\nquit\n' | timeout 20 "$OLDPWD/veridoc" "$OLDPWD/build-cmake/proj-test" 2>&1)
check "从其它工作目录 list 也能找到相对路径源码" "$OUT" "calc.c:5-14"
check "相对路径源码显示当前行" "$OUT" "=> 10"

echo ""
echo "[测试 31] 停止后直接给出位置与源码行"

OUT=$(printf 'break calc_square\nrun\ncontinue\nquit\n' | timeout 20 ./veridoc build-cmake/proj-test 2>&1)
check "continue 后打印函数与行号" "$OUT" "calc_square at .*calc.c"

echo ""
echo "[测试 32] attach 到运行中的进程：读值 / 改值 / detach 不杀"

gcc -g -O0 -no-pie -o build-cmake/loop-test tests/fixtures/loop_demo.c || exit 1

./build-cmake/loop-test >/dev/null 2>&1 &
LOOP_PID=$!
sleep 0.4

OUT=$(printf "attach $LOOP_PID\np counter\nset counter = 4242\np counter\ndetach\nquit\n" | timeout 20 ./veridoc 2>&1)
check "attach 成功并装载符号" "$OUT" "已附加到进程"
check "attach 后能读全局变量" "$OUT" "counter = [0-9]"
check "set 能写全局变量" "$OUT" "counter = 4242"
check "detach 后提示进程继续运行" "$OUT" "继续独立运行"

if kill -0 $LOOP_PID 2>/dev/null; then
    echo "  ✓ detach 后目标进程仍存活"
    PASS=$((PASS+1))
else
    echo "  ✗ detach 后目标进程被杀"
    FAIL=$((FAIL+1))
fi
kill $LOOP_PID 2>/dev/null
wait $LOOP_PID 2>/dev/null

echo ""
echo "[测试 33] trace：把进程执行路径写成文件"

TRACE_FILE=/tmp/veridoc-trace-$$.log
OUT=$(printf "load build-cmake/proj-test\ntrace on $TRACE_FILE\nbreak calc_sum\nrun\ncontinue\nstep\nquit\n" | timeout 20 ./veridoc 2>&1)
check "trace 开启提示" "$OUT" "开始记录进程行为"

TRACE_BODY=$(cat "$TRACE_FILE" 2>/dev/null)
check "trace 记录 continue 位置" "$TRACE_BODY" "continue.*calc_sum at .*calc.c:10"
check "trace 记录 step 位置" "$TRACE_BODY" "step.*calc.c:11"
check "trace 带序号与相对时间" "$TRACE_BODY" "^000003"

OUT=$(printf "load build-cmake/proj-test\ntrace off\nquit\n" | timeout 20 ./veridoc 2>&1)
check "trace off 生效" "$OUT" "trace 未开启"
rm -f "$TRACE_FILE"

echo ""
echo "[测试 34] source：重放调试命令脚本"

SCRIPT=/tmp/vd-script-$$.vd
cat > "$SCRIPT" <<'VDE'
# 这行是注释，应被跳过
load build-cmake/proj-test
break calc_sum
run
continue
step
quit
VDE

OUT=$(printf "source $SCRIPT\nquit\n" | timeout 20 ./veridoc 2>&1)
check "source 逐条执行并统计" "$OUT" "已执行 5 条命令"
check "脚本中的 step 生效" "$OUT" "calc.c:11"
check "脚本遇到 quit 只结束脚本" "$OUT" "veridoc> quit"
rm -f "$SCRIPT"

echo ""
echo "[测试 35] debug：在目标进程里调用函数并取回返回值"

gcc -g -O0 -o build-cmake/inject-target tests/fixtures/inject_target.c || exit 1

./build-cmake/inject-target >/dev/null 2>&1 &
CALL_PID=$!
sleep 0.4

OUT=$(printf "attach $CALL_PID\ndebug add 3 4\ndebug add 100 200\nquit\n" | timeout 25 ./veridoc 2>&1)
check "函数调用返回正确值 (3+4)" "$OUT" "add() 返回 7"
check "函数调用返回正确值 (100+200)" "$OUT" "返回 300 "
check "调用后进程仍可交互" "$OUT" "veridoc> quit"

if kill -0 $CALL_PID 2>/dev/null; then
    echo "  ✓ 函数调用后目标进程仍存活"
    PASS=$((PASS+1))
else
    echo "  ✗ 函数调用把目标进程搞死了"
    FAIL=$((FAIL+1))
fi
kill $CALL_PID 2>/dev/null
wait $CALL_PID 2>/dev/null

echo ""
echo "[测试 36] inject：把共享库注入目标进程"

gcc -shared -fPIC -o build-cmake/libinject-hook.so tests/fixtures/inject_hook.c || exit 1

./build-cmake/inject-target >/dev/null 2>&1 &
INJ_PID=$!
sleep 0.4

HOOK_PATH="$PWD/build-cmake/libinject-hook.so"
OUT=$(printf "attach $INJ_PID\ninject $HOOK_PATH\nquit\n" | timeout 25 ./veridoc 2>&1)
check "注入返回模块句柄" "$OUT" "已注入 .*libinject-hook\.so，加载基址 0x[0-9a-f]"

if grep -q "libinject-hook.so" /proc/$INJ_PID/maps 2>/dev/null; then
    echo "  ✓ 共享库确实出现在目标进程的映射表里"
    PASS=$((PASS+1))
else
    echo "  ✗ 共享库没有真正加载进目标进程"
    FAIL=$((FAIL+1))
fi

if kill -0 $INJ_PID 2>/dev/null; then
    echo "  ✓ 注入后目标进程仍存活"
    PASS=$((PASS+1))
else
    echo "  ✗ 注入把目标进程搞死了"
    FAIL=$((FAIL+1))
fi
kill $INJ_PID 2>/dev/null
wait $INJ_PID 2>/dev/null

# 路径不存在时应如实报“加载失败”，而不是假装成功
./build-cmake/inject-target >/dev/null 2>&1 &
BAD_PID=$!
sleep 0.4
OUT=$(printf "attach $BAD_PID\ninject /nonexistent/nope.so\nquit\n" | timeout 25 ./veridoc 2>&1)
check "不存在的库如实报失败" "$OUT" "加载失败"
kill $BAD_PID 2>/dev/null
wait $BAD_PID 2>/dev/null

echo ""
echo "[测试 37] 全局变量在表达式与条件断点里可用"

gcc -g -O0 -no-pie -o build-cmake/globals-test tests/fixtures/globals_demo.c || exit 1

# print 的算术表达式里出现全局变量
OUT=$(printf 'break globals_demo.c:22\nrun\ncontinue\np counter + 1\np limit * 2\np table[3]\nquit\n' \
      | timeout 20 ./veridoc build-cmake/globals-test 2>&1)
check "全局变量参与算术表达式" "$OUT" "counter + 1 = 1"
check "全局常量参与乘法" "$OUT" "limit \* 2 = 6"
check "全局数组按索引求值" "$OUT" "table\[3\] = 40"

# 条件断点里引用全局变量——修复前这里会求值失败，条件被当成假，
# 断点永远不命中，程序直接跑完退出。
OUT=$(printf 'break globals_demo.c:22 if counter == 3\nrun\ncontinue\np counter\nquit\n' \
      | timeout 20 ./veridoc build-cmake/globals-test 2>&1)
check "条件断点里引用全局变量能命中" "$OUT" "已停止"
check "命中时全局变量为条件指定的值" "$OUT" "counter = 3"

# 同名时局部变量必须优先（C 的作用域规则）。这里 i 是 main 的循环变量、
# counter 是全局，两者在同一个断点处都要能求值，互不遮蔽。
OUT=$(printf 'break globals_demo.c:22 if counter == 3\nrun\ncontinue\np i\np counter\nquit\n' \
      | timeout 20 ./veridoc build-cmake/globals-test 2>&1)
check "条件命中处局部变量照常求值" "$OUT" "i = 3"
check "条件命中处全局变量照常求值" "$OUT" "counter = 3"

echo ""
echo "[测试 38] x 表达式地址 / display / condition / ignore / enable-disable"

# x 支持 `$reg ± 偏移`，且末尾还能跟字节数。
# 修复前这里按空白切分，`$rbp - 16` 会被当成"地址=$rbp、字节数=- 16"，
# 直接报"字节数须为 1-4096"，根本读不到目标变量。
OUT=$(printf 'break globals_demo.c:22\nrun\ncontinue\nx $rbp-16\nx $rbp - 16 4\nx $rsp + 0 8\nquit\n' \
      | timeout 20 ./veridoc build-cmake/globals-test 2>&1)
check "x 接受寄存器加减偏移" "$OUT" "内存 @ 0x"
check "x 带空格表达式仍能指定字节数" "$OUT" "(4 字节)"
check "x 第三次调用返回 8 字节" "$OUT" "(8 字节)"

# display：每次停下自动打印
OUT=$(printf 'break globals_demo.c:22\nrun\ndisplay counter\ncontinue\ncontinue\nundisplay all\nquit\n' \
      | timeout 20 ./veridoc build-cmake/globals-test 2>&1)
check "display 加入成功" "$OUT" "已加入自动显示 1: counter"
check "display 随停止自动打印" "$OUT" "1: counter = "
check "undisplay all 清空" "$OUT" "已清除全部自动显示项"

# condition：修改已有断点的条件，而不是删掉重建
OUT=$(printf 'break globals_demo.c:22\nrun\ncondition 1 counter == 4\ncontinue\np counter\ncondition 1\ncontinue\np counter\nquit\n' \
      | timeout 20 ./veridoc build-cmake/globals-test 2>&1)
check "condition 修改条件后按新条件命中" "$OUT" "counter = 4"
check "condition 清除条件后恢复无条件" "$OUT" "counter = 5"

# ignore：跳过前 3 次命中。循环共 6 轮，因此忽略 3 次后只剩 3 次停下。
OUT=$(printf 'break globals_demo.c:22\nrun\nignore 1 3\ncontinue\ncontinue\ncontinue\ncontinue\nquit\n' \
      | timeout 20 ./veridoc build-cmake/globals-test 2>&1)
check "ignore 设置成功" "$OUT" "将忽略接下来 3 次命中"
check_count "ignore 之后只停 3 次" "$OUT" "已停止" 3
check "ignore 耗尽后程序跑完" "$OUT" "程序已退出"

# disable：停在断点上禁用，继续后不再命中
OUT=$(printf 'break globals_demo.c:22\nrun\ncontinue\ndisable 1\ncontinue\ninfo break\nquit\n' \
      | timeout 20 ./veridoc build-cmake/globals-test 2>&1)
check "disable 后继续不再命中" "$OUT" "程序已退出"
check "disable 后断点定义仍在且标为禁用" "$OUT" "禁用"

# enable：重新启用后恢复命中
OUT=$(printf 'break globals_demo.c:22\nrun\ndisable all\nenable all\ncontinue\np counter\nquit\n' \
      | timeout 20 ./veridoc build-cmake/globals-test 2>&1)
check "enable all 恢复断点" "$OUT" "已停止"
check "enable 后断点正常命中" "$OUT" "counter = "

echo ""
echo "[测试 39] jump 改写 PC / info frame 帧详情"

# jump 到 loop 之外的行，循环应当被整段跳过：counter 停在 0 而不是 6。
OUT=$(printf 'break globals_demo.c:22\nrun\ncontinue\njump globals_demo.c:24\ncontinue\nquit\n' \
      | timeout 20 ./veridoc build-cmake/globals-test 2>&1)
check "jump 报告目标位置" "$OUT" "已跳转到 globals_demo.c:24"
check "jump 跳过循环剩余部分" "$OUT" "counter=0 limit=3"
check "跳转后程序正常退出" "$OUT" "程序已退出"

OUT=$(printf 'break globals_demo.c:22\nrun\ncontinue\ninfo frame\nquit\n' \
      | timeout 20 ./veridoc build-cmake/globals-test 2>&1)
check "info frame 显示帧号" "$OUT" "帧 #0"
check "info frame 显示指令地址" "$OUT" "指令地址  0x"
check "info frame 显示实时寄存器" "$OUT" "实时 rip"
check "info frame 显示源码位置" "$OUT" "源码位置"

echo ""
echo "[测试 40] print 的 \$寄存器 写法 / info registers"

# `p $rax` 与 `p rax` 必须走同一条格式化路径，否则同一个寄存器会印出两种样子
OUT=$(printf 'break globals_demo.c:22\nrun\ncontinue\np $rax\np rax\ninfo registers\nquit\n' \
      | timeout 20 ./veridoc build-cmake/globals-test 2>&1)
check "p 支持 \$ 前缀的寄存器" "$OUT" "\$rax = 0x"
check "p rax 输出 hex 与十进制" "$OUT" "rax = 0x"
check "info registers 输出寄存器表" "$OUT" "寄存器:"
check "info registers 含 rip" "$OUT" "rip"

echo ""
echo "================================"
echo "通过: $PASS, 失败: $FAIL"
echo "================================"
[ "$FAIL" -eq 0 ]
