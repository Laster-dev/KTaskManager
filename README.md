# KTaskManager

[![Build & Release](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml/badge.svg)](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml)
[![Latest Release](https://img.shields.io/github/v/release/Laster-dev/KTaskManager?include_prereleases&label=Release)](https://github.com/Laster-dev/KTaskManager/releases)

一款基于 **C++20** 与 [**KerneTile / KTUI**](https://github.com/Laster-dev/KerneTile) 打造的现代化 Windows 11 风格任务管理器：纯原生单文件可执行程序、零异常（`/EHs-c-`）、零 RTTI（`/GR-`）、零 VC++ Redistributable 依赖，兼具极致轻量体积与深度系统控制能力。

## 界面展示

<table>
  <tr>
    <td align="center"><b>单进程 ETW 文件 I/O 实时监控</b></td>
    <td align="center"><b>单进程线程与模块（起始符号解析）</b></td>
  </tr>
  <tr>
    <td><img src="docs/screenshots/process-monitor-fileio.jpg" alt="单进程 ETW 文件 I/O 实时监控" width="100%" /></td>
    <td><img src="docs/screenshots/process-monitor-threads.jpg" alt="单进程线程与模块监控" width="100%" /></td>
  </tr>
</table>

## 主要特性

- **进程**：支持应用分组与进程树视图、实时 CPU / 内存 / 磁盘 / ETW 进程级网络占用热力着色、效率模式（Efficiency Mode）、按住 `Ctrl` 冻结排序、自定义显示列与列宽持久化、进程检查器（模块/句柄/线程/命令行深度详情）、等待链分析与转储文件创建。
- **单进程实时监控与 ETW 追踪**：支持从进程/详细信息列表右键开启独立侧边栏监控页（高清程序图标 + 进程退出自动清理），内置 CPU / 内存 / I/O / 网络 / GPU 实时波形与点击冻结数值探针，以及基于现代 ETW 的文件 I/O、线程与模块（含起始符号解析）、网络与 DNS 实时追踪。
- **性能**：CPU（总体与逻辑核心视图、内核时间叠加）、内存、磁盘、网络、GPU（多引擎网格/焦点/列表视图）与电池实时波形图表，支持简洁摘要视图模式及点击图表冻结查看历史瞬时数值。
- **应用历史记录**：直连 Windows 原生 `srumapi.dll`（`SruUpdateStats` / `SruQueryStats`），毫秒级读取与系统任务管理器一致的 CPU 时间与网络用量，并与系统任务管理器“删除使用情况历史记录”时间点双向同步。
- **启动应用 / 用户 / 详细信息 / 服务 / 连接**：
  - 启动项启停、删除与上次 BIOS 时间显示；
  - 多用户会话资源汇总、断开/注销；
  - 40+ 可选列的详细信息表与优先级/相关性/暂停恢复控制；
  - Windows 服务启停、重启、启动类型修改与系统原生服务图标；
  - 实时 TCP/UDP（IPv4/IPv6）连接监控与一键断开 TCP 连接。
- **运行新任务（全权限启动）**：
  - 可编辑历史下拉框，双向对接系统 `Win+R`（`RunMRU`）历史记录，支持回车直启；
  - 支持 **低权限 (Low Integrity)**、**标准用户 (Medium)**、**管理员 (Administrator)**、**SYSTEM** 与 **TrustedInstaller** 五级权限启动（即使当前为管理员也能降权启动低/标准权限进程）。
- **系统集成与体验**：
  - 支持在设置中一键**替换系统任务管理器**（IFEO `taskmgr.exe`，接管 `Ctrl+Shift+Esc` 与任务栏入口），并保留一键**打开原生任务管理器**入口；
  - 单实例互斥运行（重复启动自动唤醒并置前已有窗口，支持跨 UIPI）；
  - 系统托盘最小化、置顶按钮、深/浅色 Fluent 2 主题与 Mica / MicaAlt 云母背景、文件锁检查器（Restart Manager）。

## 快捷键

| 快捷键 | 功能 |
| --- | --- |
| `F5` | 立即刷新全部采样数据 |
| `Ctrl + F` | 聚焦顶部全局搜索框 |
| `Alt + N` | 打开“创建新任务”对话框 |
| `Space` | 暂停 / 恢复实时数据更新 |
| `Ctrl`（按住） | 冻结进程 / 详细信息列表排序 |

## 下载

前往 [GitHub Releases](https://github.com/Laster-dev/KTaskManager/releases) 下载 `KTaskManager-windows-x64.exe`，双击即可运行，无需安装任何运行库。

## 从源码构建

### 环境要求

- Windows 10 / 11 (x64)
- Visual Studio 2022 / 2026（含 C++ 桌面开发工具与 Windows SDK）
- CMake ≥ 3.20、Ninja

### 1. 极致最小体积构建（Clang-CL `-Oz` + Full LTO + Hybrid CRT，与 CI 发布一致）

在 Visual Studio Developer Command Prompt (`x64`) 中执行：

```bat
cmake -B build-rel -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DBUILD_TESTING=OFF -DKTM_BUILD_CLI=OFF ^
  -DCMAKE_CXX_COMPILER=clang-cl.exe ^
  -DCMAKE_LINKER=lld-link.exe ^
  -DCMAKE_AR=llvm-lib.exe
cmake --build build-rel --target KTaskManager --parallel
```

### 2. 使用 MSVC CMake Preset 构建（含 CLI 与单元测试）

```bat
cmake --preset win-msvc-release
cmake --build --preset win-msvc-release
ctest --preset win-msvc-release --output-on-failure
```

## 架构概览

- `core/` (`ktm_core`)：零异常、零 RTTI 的纯逻辑 Windows 内核采集与控制层（NT API / PDH / DXGI / ETW / SRUM / SCM / Restart Manager / WTS / Token 权限管理）。
- `ui/` (`KTaskManager`)：基于 KerneTile & KTUI（Fluent 2 / Mica / 脏瓦片光栅管线）的原生桌面界面与托盘宿主。
- `cli/` (`ktm_cli`)：命令行诊断与采集验证工具。
- `tests/`：单元测试、实时采集测试与控制器沙箱测试。
