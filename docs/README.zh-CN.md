<div align="center">

# KTaskManager

**一款为 Windows 10 / 11 打造的极致轻量、丝滑流畅的原生 Fluent 2 任务管理器**

[![Build & Release](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml/badge.svg)](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml)
[![Latest Release](https://img.shields.io/github/v/release/Laster-dev/KTaskManager?include_prereleases&label=Release)](https://github.com/Laster-dev/KTaskManager/releases)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](../LICENSE)
[![Platform: Windows x64](https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0078D4.svg)](https://github.com/Laster-dev/KTaskManager/releases)

[English](../README.md) | **简体中文** | [繁體中文](README.zh-TW.md) | [日本語](README.ja.md) | [한국어](README.ko.md)

</div>

---

**KTaskManager** 是一款使用 C++20 编写的现代化 Windows 任务管理器：**单文件绿色免安装、极低内存与 CPU 占用、100% 对齐 Windows 原生任务管理器数据口径**。

无需安装任何运行库（无 .NET / Electron / WebView2），双击即用；也可在设置中一键接管 `Ctrl + Shift + Esc`，无缝替代系统自带的任务管理器。

## 界面预览

<table>
  <tr>
    <td align="center"><b>进程管理（分组与热力着色）</b></td>
    <td align="center"><b>性能监控（CPU / 内存 / 磁盘 / 网络 / GPU / 电池 / 蓝牙）</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/processes.png" alt="进程管理" width="100%" /></td>
    <td><img src="screenshots/performance.png" alt="性能监控" width="100%" /></td>
  </tr>
  <tr>
    <td align="center"><b>文件锁检查器</b></td>
    <td align="center"><b>五级权限运行新任务</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/file-lock.png" alt="文件锁检查器" width="100%" /></td>
    <td><img src="screenshots/run-new-task.png" alt="五级权限运行新任务" width="100%" /></td>
  </tr>
</table>

<details>
<summary>展开查看更多页面截图（应用历史、启动应用、用户、详细信息、服务、连接、系统与 MCP 设置）</summary>

<table>
  <tr>
    <td align="center"><b>应用历史记录</b></td>
    <td align="center"><b>启动应用</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/app-history.png" alt="应用历史记录" width="100%" /></td>
    <td><img src="screenshots/startup.png" alt="启动应用" width="100%" /></td>
  </tr>
  <tr>
    <td align="center"><b>用户</b></td>
    <td align="center"><b>详细信息</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/users.png" alt="用户" width="100%" /></td>
    <td><img src="screenshots/details.png" alt="详细信息" width="100%" /></td>
  </tr>
  <tr>
    <td align="center"><b>服务</b></td>
    <td align="center"><b>网络连接</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/services.png" alt="服务" width="100%" /></td>
    <td><img src="screenshots/connections.png" alt="网络连接" width="100%" /></td>
  </tr>
  <tr>
    <td align="center" colspan="2"><b>系统与权限 / 一键替换任务管理器 / AI MCP 接入</b></td>
  </tr>
  <tr>
    <td colspan="2"><img src="screenshots/settings-system.png" alt="系统与权限设置" width="100%" /></td>
  </tr>
</table>

</details>

## 核心特性

- **极致轻量，秒开无负担**：单文件绿色免安装，自身内存与 CPU 占用极低，高负载下依然秒开；支持零 GPU 软渲染回退，兼容 Windows Server 与远程桌面。
- **原生 Fluent 2 视觉体验**：基于自研渲染引擎 [KerneTile](https://github.com/Laster-dev/KerneTile)，支持 **Mica（云母）**、**Mica Alt（深层云母）**、**Acrylic（亚克力）**、深浅色主题及 8 国语言切换。
- **与原生数据 100% 一致**：直连 Windows 内核、D3DKMT、IP Helper 与 SRUM 接口，进程分组、性能统计与应用历史与系统任务管理器完全对齐。
- **全维度性能监控**：
  - **CPU**：总览与逻辑核心波形、内核时间、P-Core / E-Core 混合架构拓扑、EMI 封装功耗。
  - **内存**：实时内存构成条（使用中 / 已修改 / 备用 / 可用）与 Standby List 备用内存清理。
  - **磁盘**：NVMe / SSD / HDD 活动时间、读写速率、响应时间与 SMART 温度。
  - **网络**：活跃物理与虚拟网络适配器（Wi-Fi SSID / 信号强度、以太网、VMware 等）及 IPv4 / IPv6 详情。
  - **GPU 与 NPU（AI PC 原生支持）**：D3DKMT 多引擎监控（3D / Copy / 视频编解码 / Compute），并原生支持 Intel Core Ultra / AMD Ryzen AI / Snapdragon X 的 **MCDM Compute-Only NPU**。
  - **电池与电源计划一键切换**：实时电量/充放电功率/健康度监控，并在电池右键菜单与系统托盘菜单中支持一键切换 Windows 电源计划。
  - **蓝牙设备监控**：纯 Win32（`bthprops.cpl` + PnP，零 WinRT 开销）展示本机蓝牙适配器状态、可滚动的经典蓝牙与 BLE 设备列表、**实时设备电量百分比**、右键复制 MAC 地址或移除设备。
- **内置高频实用工具**：
  - **单进程独立实时监控**：右键任意进程打开专属侧栏页，实时追踪 CPU/内存/GPU 曲线、ETW 文件读写、网络与 DNS 请求、线程与模块。
  - **文件锁检查器**：拖入被占用的文件即可秒查锁定进程并一键处理。
  - **WSL 进程监控**：通过 `AF_HYPERV` 实时查看 WSL 发行版与 Linux 进程状态。
  - **五级权限运行新任务**：与系统 `Win + R` 历史互通，支持低权限、标准用户、管理员、`SYSTEM`、`TrustedInstaller` 启动。
  - **CLI 与 AI MCP Server**：同一个 `KTaskManager.exe` 同时支持 `--summary --json`、`--performance` 命令行模式与本地 stdio **MCP Server**，方便 AI 助手直接诊断系统性能。

## 与同类软件对比

| 对比维度 | **KTaskManager** | **Windows 原生任务管理器** | **Argus** | **Process Explorer / System Informer** |
| --- | --- | --- | --- | --- |
| **体积与资源占用** | **单文件免安装，低内存、支持零 GPU 运行** | 系统自带 | 内存较高（常驻 200MB+） | 较轻量，传统 Win32 界面 |
| **外观与流畅度** | **原生 Mica / Mica Alt / Acrylic，高帧率顺滑** | 基础 Mica，偶发卡顿 | 现代原生风格 | 经典高密度表格 |
| **与原生数据一致性** | **100% 对齐（含 SRUM 应用历史）** | 原版基准 | 自定义统计口径 | 偏内核调试口径 |
| **特色实用功能** | 单进程 ETW、文件锁检查、NPU & 蓝牙、WSL、五级权限、电源计划切换、CLI + MCP | 基础标签页 | 长期历史、进程规则、MCP | 深度内核/句柄调试 |

## 常用快捷键

| 快捷键 | 功能 |
| --- | --- |
| `F5` | 立即刷新全部数据 |
| `Ctrl + F` | 定位到顶部全局搜索框 |
| `Alt + N` | 打开「运行新任务」对话框 |
| `Space` | 暂停 / 恢复实时刷新 |
| `Ctrl`（按住） | 暂时冻结列表排序，方便精准点击 |

## 下载与系统要求

前往 [GitHub Releases](https://github.com/Laster-dev/KTaskManager/releases) 下载 `KTaskManager-windows-x64.exe`，或在 ARM64 Windows 上下载原生的 `KTaskManager-windows-arm64.exe`，双击即可运行。

- **最低系统要求**：**Windows 10 1607 (Build 14393)** 或 **Windows Server 2016** 及以上，使用受支持的 64 位 x64 或 ARM64 版本。
- **推荐系统**：**Windows 11 (22H2+)**，可完整体验原生 Mica / Mica Alt / Acrylic 材质与 Fluent 2 动效。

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

### 3. KerneTile UI 框架修改规范
- **严禁直接修改本仓库的 `third_party/kernetile/` 文件**。
- 对 [KerneTile](https://github.com/Laster-dev/KerneTile) UI 框架的任何修复或改动，必须在同级上层目录的 `../KerneTile` 仓库中完成并通过 `python scripts/amalgamate.py --out dist/amalgamation` 打包后，再将打包产物（`kernetile.hpp` / `kernetile.cpp`）同步至本仓库的 `third_party/kernetile/` 使用。

</details>

## 问题反馈与交流

如果你在使用中遇到问题或有功能建议，欢迎前往 [GitHub Issues](https://github.com/Laster-dev/KTaskManager/issues) 提交反馈，或加入 QQ 群交流：

- **QQ 群**：`413776582`（KTaskManager）

<img src="assets/qq-group.png" alt="KTaskManager QQ 群二维码" width="240" />

## Code Signing Policy

Free code signing provided by [SignPath.io](https://signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

- **Committers, Reviewers, and Approvers**: [Laster-dev](https://github.com/Laster-dev)
- **Privacy Policy**: KTaskManager runs completely locally on your device and does not collect, store, or upload any personal data or telemetry.
- **License**: [MIT License](../LICENSE)
