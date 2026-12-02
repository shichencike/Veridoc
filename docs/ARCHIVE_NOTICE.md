# Veridoc 归档说明

> 归档日期：**2026-12-02**  
> 归档版本：**v0.2.2**<br>
> 项目状态：**冻结快照，不再接受功能变更、issue 修复或 PR**（GitHub 仓库是否设为只读归档见 [§7](#7-github-仓库的只读归档)）

---

## 1. 这次归档封存了什么

归档把下面四类内容冻结在**同一个提交**、**同一个版本标签**下：

| 类别 | 内容 |
|---|---|
| 代码 | 纯 C 实现、POSIX ptrace 后端、Windows Debug API 后端、公共层、注入/调用桩 |
| 文档 | 本目录全部 Markdown、README、内建 `help` 文档表 |
| 测试 | 40 组 / 209 项端到端断言、PE DWARF harness、夹具 |
| 工具 | QEMU 裸机验证镜像构建脚本、加载器、导出规格、Release/CI 工作流 |

这意味着：你看到的文档、代码和测试**互相指向同一份现实**，不会出现“文档说有、代码没有”或“测试过了、文档没写”的漂移。

---

## 2. 最终能力快照

- 平台：Linux / Termux（ptrace + ELF + DWARF）、Windows（Debug API + PE/COFF + 可选 DWARF）。
- 命令：断点、条件断点、ignore、enable/disable、监视点、信号捕获、源码级/指令级单步、until、finish、jump、多帧、多线程、源码查看、表达式求值、内存查看、变量写入、display、trace、source、attach/detach、debug、inject、help。
- 特殊能力：在目标进程里调用函数、注入 DLL/.so、借当前线程执行桩并恢复现场、裸机 QEMU 加载真实 PE 代码。
- 版本串：`VD_VERSION "0.2.2"`。

逐项说明见 [USER_MANUAL.md](USER_MANUAL.md)，实现见 [ARCHITECTURE.md](ARCHITECTURE.md)，验证等级见 [TESTING.md](TESTING.md)。

---

## 3. 归档时的验证基线

| 验证线 | 结果 |
|---|---|
| Linux 完整端到端 | **209 项断言全部通过**（40 组场景） |
| Linux 无 DWARF 精简构建 | 通过，`break/run/regs` 冒烟通过 |
| Windows MinGW 交叉编译 | 通过，产物 `veridoc.exe` 非空 |
| Windows MSYS2 原生构建（基础配置） | 通过，`help break` 可用；PE DWARF 由 Linux harness 覆盖 |
| PE 内嵌 DWARF harness | 通过 |
| QEMU 裸机 PE 执行 | 真实 PE 代码返回 `veridoc 版本 = 0.2.2` |
| 文档—代码一致性 | `help` 数据源与 CLI 分发逐条对应 |

未纳入基线的部分已在 [WINDOWS_INJECTION.md](WINDOWS_INJECTION.md) 与 [FAQ_AND_LIMITATIONS.md](FAQ_AND_LIMITATIONS.md) 明确标出，主要是 Windows 真机 DLL 注入与 Win64 `debug` 的端到端回归。

---

## 4. 如何取用

### 4.1 克隆仓库

```bash
git clone https://github.com/shichencike/Veridoc.git
cd Veridoc
git checkout v0.2.2
```

代码已冻结在 `v0.2.2`，可克隆、下载、打 tag 引用。仓库是否处于 GitHub 的"只读归档"状态，见 [§7](#7-github-仓库的只读归档)。

### 4.2 下载 Release

推送 `v0.2.2` 标签后，GitHub Actions 会自动创建 Release，包含：

- `veridoc-linux-x86_64`
- `veridoc-windows-x86_64.exe`

### 4.3 离线归档包

归档同时生成源码压缩包（不含构建产物），便于离线审计或长期保存。压缩包内容对应 `v0.2.2` 的完整源码树。

---

## 5. 归档后不再发生的事

- 不修 bug；
- 不加命令；
- 不更新依赖；
- 不响应 issue；
- 不合并 PR；
- 不改文档措辞来“追热点”。

这不是项目死亡，而是**结论已经写清楚**：能力冻结、边界冻结、文档冻结。

---

## 6. 如果你想继续

请 fork 这个快照，然后在自己的仓库里推进。建议保留归档版的三个原则：

1. 任何新能力都必须同时有代码、内建文档、端到端测试；
2. 验证等级要如实标注，不把“能构建”说成“端到端可用”；
3. 不把项目定位成“打过 gdb”，而是“自己完全掌握的实验平台”。

---

## 7. GitHub 仓库的只读归档

本文说的"归档"指**项目层面的冻结**：代码、文档、测试、CI、Release 全部停在 `v0.2.2`，不再改动。这与 GitHub 网页上那个把仓库设为只读的 **Archive** 开关是两件事。

截至封存时，仓库 `shichencike/Veridoc` **尚未在 GitHub 上切换为只读归档状态**：自动化所用的 fine-grained PAT 没有 `administration` 权限，调用归档接口返回 `403 Resource not accessible by personal access token`。因此这份快照通过 `v0.2.2` 标签、Release 与离线归档包来固定，而不依赖仓库只读开关。

仓库所有者若希望连 GitHub 页面也变成只读，在网页端手动完成即可（一次操作，随时可撤销）：

1. 打开仓库 → **Settings**；
2. 滑到最底部 **Danger Zone** → **Archive this repository**；
3. 确认后仓库变为只读归档。

设为只读后不影响克隆、下载 Release 或引用 `v0.2.2` 标签；仅停止 push / issue / PR。这一步不影响本快照的完整性与可复现性。

---

## 8. 最后一句话

Veridoc 到这里圆满结束：它不是最强的调试器，但它是一份**完整、可读、可复现、且诚实标明边界**的调试器实现与文档集。

回到 [文档索引](INDEX.md)。
