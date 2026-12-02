cmake_minimum_required(VERSION 3.16)
project(veridoc VERSION 0.2.1 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(VD_WITH_DWARF "启用 DWARF 源码级调试（需要 libdwarf）" ON)
option(VD_WINDOWS_DWARF "Windows 下启用 PE 内嵌 DWARF 行号与局部变量求值（需要 MinGW libdwarf）" OFF)
option(VD_STATIC     "尽量静态链接" OFF)

# -------------------------------------------------------------------
# 公共源文件（三平台共用）
# -------------------------------------------------------------------
set(VD_COMMON_SOURCES
    src/api.c
    src/var_eval.c
    src/docs.c
    src/util.c
    src/source.c
    src/main.c
    src/inject_common.c
    src/platform/breakpoint_common.c
    src/platform/thread_common.c
    src/platform/disasm_capstone.c
)

set(VD_PLATFORM_DEPS "")

# -------------------------------------------------------------------
# 依赖检测（在定义目标之前，便于决定源文件）
# -------------------------------------------------------------------
if(WIN32)
    find_path(CAPSTONE_INCLUDE_DIR capstone/capstone.h)
    find_library(CAPSTONE_LIBRARY NAMES capstone capstone4)

    # Windows 可选 DWARF 行号（MinGW/MSYS2 需安装 libdwarf）
    set(VD_HAVE_WIN_DWARF OFF)
    if(VD_WINDOWS_DWARF)
        find_library(WDWARF_LIBRARY NAMES dwarf)
        find_path(WDWARF_INCLUDE_DIR libdwarf/libdwarf.h)
        if(WDWARF_LIBRARY AND WDWARF_INCLUDE_DIR)
            set(VD_HAVE_WIN_DWARF ON)
        else()
            message(WARNING "未找到 Windows 版 libdwarf，PE DWARF 行号不可用")
        endif()
    endif()
else()
    find_library(CAPSTONE_LIBRARY NAMES capstone)
    find_library(READLINE_LIBRARY NAMES readline)

    # ELF 符号解析必需 libelf（即使无 DWARF 也要链接）
    find_library(ELF_LIBRARY NAMES elf)

    # DWARF 依赖检测
    set(VD_HAVE_DWARF OFF)
    if(VD_WITH_DWARF)
        find_library(DWARF_LIBRARY NAMES dwarf)
        find_path(DWARF_INCLUDE_DIR libdwarf/libdwarf.h)
        if(DWARF_LIBRARY AND ELF_LIBRARY AND DWARF_INCLUDE_DIR)
            set(VD_HAVE_DWARF ON)
        else()
            message(WARNING "libdwarf 缺失，降级为无 DWARF 构建（仍保留 ELF 符号解析）")
        endif()
    endif()
endif()

# -------------------------------------------------------------------
# 平台后端
# -------------------------------------------------------------------
if(WIN32)
    message(STATUS "平台: Windows (Win32 Debug API)")
    add_definitions(-DVD_NO_READLINE -D_WIN32_WINNT=0x0601 -DWIN32_LEAN_AND_MEAN)
    set(VD_PLATFORM_SOURCES
        src/platform/windows/backend.c
        src/platform/windows/pe_info.c
        src/platform/windows/inject.c
    )
    if(VD_HAVE_WIN_DWARF)
        add_definitions(-DVD_WINDOWS_WITH_DWARF)
        # DWARF 变量/CFI 加载器本身与平台无关（VA->RVA 由 vd_dwarf_addr_base 提供）
        list(APPEND VD_PLATFORM_SOURCES
             src/platform/posix/dwarf_vars.c
             src/platform/windows/dwarf_lines.c)
        list(APPEND VD_PLATFORM_DEPS ${WDWARF_LIBRARY})
        set(DWARF_INCLUDE_DIR ${WDWARF_INCLUDE_DIR})
    endif()
    if(CAPSTONE_INCLUDE_DIR AND CAPSTONE_LIBRARY)
        list(APPEND VD_PLATFORM_DEPS ${CAPSTONE_LIBRARY})
    else()
        message(WARNING "未找到 Capstone，反汇编功能将受限")
        add_definitions(-DVD_NO_CAPSTONE)
    endif()
    list(APPEND VD_PLATFORM_DEPS kernel32 user32)
else()
    message(STATUS "平台: POSIX (Linux / Termux / Android), ptrace backend")
    set(VD_PLATFORM_SOURCES
        src/platform/posix/backend.c
        src/platform/posix/elf_info.c
        src/platform/posix/pie.c
        src/platform/posix/siginfo.c
        src/platform/posix/inject_posix.c
    )
    if(ELF_LIBRARY)
        list(APPEND VD_PLATFORM_DEPS ${ELF_LIBRARY})
    endif()
    if(VD_HAVE_DWARF)
        list(APPEND VD_PLATFORM_SOURCES
             src/platform/posix/dwarf_info.c
             src/platform/posix/dwarf_vars.c)
        # 静态 libdwarf 需要 zlib（compression section）；动态版也能安全链接
        list(APPEND VD_PLATFORM_DEPS ${DWARF_LIBRARY} z)
    else()
        add_definitions(-DVD_NO_DWARF)
        list(APPEND VD_PLATFORM_SOURCES src/platform/posix/dwarf_stub.c)
    endif()
    if(CAPSTONE_LIBRARY)
        list(APPEND VD_PLATFORM_DEPS ${CAPSTONE_LIBRARY})
    else()
        message(WARNING "未找到 Capstone，反汇编功能将受限")
        add_definitions(-DVD_NO_CAPSTONE)
    endif()
    if(READLINE_LIBRARY)
        list(APPEND VD_PLATFORM_DEPS ${READLINE_LIBRARY})
    else()
        message(WARNING "未找到 readline，使用 fgets 交互")
        add_definitions(-DVD_NO_READLINE)
    endif()
endif()

# -------------------------------------------------------------------
# 目标
# -------------------------------------------------------------------
add_executable(veridoc ${VD_COMMON_SOURCES} ${VD_PLATFORM_SOURCES})

target_include_directories(veridoc PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
if(DWARF_INCLUDE_DIR)
    target_include_directories(veridoc PRIVATE ${DWARF_INCLUDE_DIR})
endif()
if(CAPSTONE_INCLUDE_DIR)
    target_include_directories(veridoc PRIVATE ${CAPSTONE_INCLUDE_DIR})
endif()

# m / dl 是 POSIX 的东西；MinGW 交叉编译时给 -ldl 会直接链接失败。
if(WIN32)
    target_link_libraries(veridoc ${VD_PLATFORM_DEPS})
else()
    target_link_libraries(veridoc ${VD_PLATFORM_DEPS} m dl)
endif()

if(VD_STATIC AND NOT WIN32)
    target_link_options(veridoc PRIVATE -static)
endif()

install(TARGETS veridoc RUNTIME DESTINATION bin)
