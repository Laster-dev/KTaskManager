# KTaskManager

[![Build & Release](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml/badge.svg)](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml)
[![Latest Release](https://img.shields.io/github/v/release/Laster-dev/KTaskManager?include_prereleases&label=Release)](https://github.com/Laster-dev/KTaskManager/releases)

一款为 **Windows 10 / 11** 打造的现代化任务管理器：**极致轻量、丝滑流畅，且与 Windows 原生任务管理器保持 100% 数据一致**。

无需安装任何运行库，单个绿色文件双击即用，既可以作为日常顺手的系统监控工具，也可以在设置中一键接管 `Ctrl + Shift + Esc`，无缝替代系统自带的任务管理器。

## 为什么选择 KTaskManager？

- **极致轻量，秒开无负担**：单文件绿色免安装，自身内存与 CPU 占用极低，高负载下依然秒开、不拖慢电脑。
- **丝滑流畅，颜值在线**：原生适配 Windows 11 Fluent 2 设计语言，支持 **Mica（云母）**、**Mica Alt（深层云母）**、**Acrylic（亚克力）** 与深浅色主题无缝切换，图表与长列表滚动全程顺滑跟手。
- **数据与原版 100% 一致**：从进程分组、CPU/内存/磁盘/网络/GPU 占用，到应用历史记录与开关机统计，均直接对接 Windows 原生系统数据接口，数字与系统自带任务管理器完全对齐，不会出现“各算各的”误差。
- **把高频痛点做到位**：内置“文件被谁占用”一键排查、单进程独立实时监控面板、一键以不同权限运行新任务，日常好用到位，又不像专业调试工具那样晦涩难懂。

## 界面预览

<table>
  <tr>
    <td align="center"><b>单进程文件读写实时监控</b></td>
    <td align="center"><b>单进程线程与模块详情</b></td>
  </tr>
  <tr>
    <td><img src="docs/screenshots/process-monitor-fileio.jpg" alt="单进程文件读写实时监控" width="100%" /></td>
    <td><img src="docs/screenshots/process-monitor-threads.jpg" alt="单进程线程与模块详情" width="100%" /></td>
  </tr>
</table>

## 与同类软件对比

| 对比维度 | **KTaskManager** | **Windows 原生任务管理器** | **Argus** | **Process Explorer / System Informer** |
| --- | --- | --- | --- | --- |
| **定位与上手难度** | 开箱即用，延续原版使用习惯并补全实用进阶能力 | 基础够用，界面熟悉 | 现代原生重构，侧重长期历史与硬件监控 | 极客/专业级，界面信息密度高 |
| **体积与资源占用** | **极小（单文件免安装，低内存、支持零 GPU 运行）** | 系统自带 | 内存占用较高（GPUI 渲染 + 历史记录，常驻 200MB+） | 较轻量，但界面偏传统 |
| **流畅度与响应** | **高帧率顺滑滚动与实时波形** | 进程较多时偶发卡顿/延迟 | GPU 加速，响应迅速 | 响应快，但缺少现代平滑动效 |
| **与原生数据一致性** | **100% 完全一致（含 SRUM 应用历史对齐）** | 原版基准 | 重新设计的统计体系，部分口径与原版不同 | 侧重内核细节，部分统计口径不同 |
| **特色实用功能** | 单进程 ETW 监控、文件锁检查、五级权限运行、一键替换系统任务管理器 | 基础进程/性能/服务管理 | 多天历史性能回溯、温度/SMART、进程规则、MCP | 深度内核句柄/符号/驱动调试 |
| **外观材质** | **原生 Mica / MicaAlt / Acrylic + 深浅色** | 基础 Mica | 原生现代风格（支持 Mica / 深浅色） | 经典 Win32 列表风格 |

## 适合哪些人群？

- **追求轻量、流畅与高颜值的 Windows 用户**：觉得原版任务管理器偶尔卡顿或功能不够顺手，想要一个原生质感、能直接替换 `Ctrl + Shift + Esc` 的日常主力工具。
- **经常遇到“文件删不掉 / 提示被占用”的用户与开发者**：无需再单独下载解锁工具，直接拖入文件即可秒查占用进程并一键处理。
- **想看清某个软件到底在干嘛的进阶用户**：右键任意进程即可开启独立监控页，直观查看它的实时 CPU/内存/GPU 曲线，以及正在读写哪些文件、连接了哪些网络地址。
- **厌倦臃肿全家桶的极简主义者**：零依赖、零后台驻留垃圾，不用的时候可以安静最小化到托盘实时看 CPU/内存/网速小图标。

## 核心功能一览

- **进程管理**：应用分组与进程树自由切换、热力着色一眼定位高占用程序、效率模式（节能降耗）、按住 `Ctrl` 冻结列表排序防止点错。
- **性能图表**：CPU（总览与逻辑核心）、内存、磁盘、网络、GPU 多引擎、电池实时波形；支持点击图表冻结查看某一瞬间的历史读数，也支持切换简洁摘要小窗。
- **单进程独立监控**：右键任意进程即可在左侧栏打开专属监控页，实时追踪该进程的磁盘文件读写、网络与 DNS 请求、线程及加载模块。
- **应用历史 / 启动项 / 用户 / 详细信息 / 服务 / 网络连接**：完整覆盖原版全部标签页，并补充实时 TCP/UDP 连接查看与一键断开功能。
- **实用小工具**：
  - **文件锁检查器**：支持直接把文件拖进窗口，立即查出是谁锁住了文件。
  - **运行新任务**：与系统 `Win + R` 历史记录互通，支持从低权限、标准用户、管理员到 SYSTEM / TrustedInstaller 五级权限启动。
  - **系统级替换**：在设置中一键接管系统任务管理器，同时保留随时打开原版任务管理器的入口。

## 常用快捷键

| 快捷键 | 功能 |
| --- | --- |
| `F5` | 立即刷新全部数据 |
| `Ctrl + F` | 定位到顶部全局搜索框 |
| `Alt + N` | 打开“运行新任务”对话框 |
| `Space` | 暂停 / 恢复实时刷新 |
| `Ctrl`（按住） | 暂时冻结列表排序，方便精准点击 |

## 下载与使用

前往 [GitHub Releases](https://github.com/Laster-dev/KTaskManager/releases) 下载 `KTaskManager-windows-x64.exe`，双击即可运行，无需安装任何运行库。

### 系统要求

- **最低支持系统**：**Windows 10 1607（Build 14393）** 或 **Windows Server 2016** 及以上（仅 64 位 x64；不支持 Windows 7 / 8 / 8.1 及 32 位系统）。
- **推荐系统**：**Windows 11（22H2 及以上）**，可完整体验原生 Mica / Mica Alt 云母材质与 Fluent 2 视觉效果（Windows 10 / Server 下自动回退至兼容渲染与背景样式）。

<details>
<summary>开发者从源码构建指南</summary>

### 环境要求
- Windows 10 / 11 (x64)
- Visual Studio 2022 / 2026（含 C++ 桌面开发工具与 Windows SDK）
- CMake ≥ 3.20、Ninja

### 1. 最小体积构建（Clang-CL + Hybrid CRT，与 Release 发布一致）
在 Visual Studio Developer Command Prompt (`x64`) 中执行：

```bat
cmake -B build-rel -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DBUILD_TESTING=OFF -DKTM_BUILD_CLI=OFF ^
  -DCMAKE_CXX_COMPILER=clang-cl.exe ^
  -DCMAKE_LINKER=lld-link.exe ^
  -DCMAKE_AR=llvm-lib.exe
cmake --build build-rel --target KTaskManager --parallel
```

### 2. MSVC CMake Preset 构建（含 CLI 与单元测试）

```bat
cmake --preset win-msvc-release
cmake --build --preset win-msvc-release
ctest --preset win-msvc-release --output-on-failure
```

</details>

## Code Signing Policy

Free code signing provided by [SignPath.io](https://signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

- **Committers, Reviewers, and Approvers**: [Laster-dev](https://github.com/Laster-dev)
- **Privacy Policy**: KTaskManager runs completely locally on your device and does not collect, store, or upload any personal data or telemetry.
- **License**: [MIT License](LICENSE)

