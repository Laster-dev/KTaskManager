<div align="center">

# KTaskManager

**A blazing-fast, ultra-lightweight, native Fluent 2 Task Manager for Windows 10 & 11**

[![Build & Release](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml/badge.svg)](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml)
[![Latest Release](https://img.shields.io/github/v/release/Laster-dev/KTaskManager?include_prereleases&label=Release)](https://github.com/Laster-dev/KTaskManager/releases)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Platform: Windows x64](https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0078D4.svg)](https://github.com/Laster-dev/KTaskManager/releases)

**English** | [简体中文](docs/README.zh-CN.md) | [繁體中文](docs/README.zh-TW.md) | [日本語](docs/README.ja.md) | [한국어](docs/README.ko.md)

</div>

---

**KTaskManager** is a modern, single-file, zero-dependency replacement for the Windows Task Manager written in C++20. It combines **ultra-low memory & CPU overhead**, **native Windows 11 Fluent 2 aesthetics** (Mica, Mica Alt, Acrylic), **100% metric parity with the built-in Windows Task Manager**, and built-in power-user tools such as per-process ETW live monitoring, File Lock Inspector, WSL process monitoring, one-click power plan switching, CLI JSON output, and an integrated stdio **MCP Server** for AI agents.

Drop the single portable `.exe` anywhere and run it immediately—or enable **Replace System Task Manager** in Settings to seamlessly take over `Ctrl + Shift + Esc`.

## Screenshots

<table>
  <tr>
    <td align="center"><b>Processes (Native Grouping & Heatmap)</b></td>
    <td align="center"><b>Performance (CPU / GPU / NPU / Battery / Bluetooth)</b></td>
  </tr>
  <tr>
    <td><img src="docs/screenshots/processes.png" alt="Processes" width="100%" /></td>
    <td><img src="docs/screenshots/performance.png" alt="Performance" width="100%" /></td>
  </tr>
  <tr>
    <td align="center"><b>File Lock Inspector</b></td>
    <td align="center"><b>5-Level Run New Task</b></td>
  </tr>
  <tr>
    <td><img src="docs/screenshots/file-lock.png" alt="File Lock Inspector" width="100%" /></td>
    <td><img src="docs/screenshots/run-new-task.png" alt="Run New Task" width="100%" /></td>
  </tr>
</table>

<details>
<summary>More Screenshots (App History, Startup, Users, Details, Services, Connections, Settings & MCP)</summary>

<table>
  <tr>
    <td align="center"><b>App History</b></td>
    <td align="center"><b>Startup Apps</b></td>
  </tr>
  <tr>
    <td><img src="docs/screenshots/app-history.png" alt="App History" width="100%" /></td>
    <td><img src="docs/screenshots/startup.png" alt="Startup Apps" width="100%" /></td>
  </tr>
  <tr>
    <td align="center"><b>Users</b></td>
    <td align="center"><b>Details</b></td>
  </tr>
  <tr>
    <td><img src="docs/screenshots/users.png" alt="Users" width="100%" /></td>
    <td><img src="docs/screenshots/details.png" alt="Details" width="100%" /></td>
  </tr>
  <tr>
    <td align="center"><b>Services</b></td>
    <td align="center"><b>Connections</b></td>
  </tr>
  <tr>
    <td><img src="docs/screenshots/services.png" alt="Services" width="100%" /></td>
    <td><img src="docs/screenshots/connections.png" alt="Connections" width="100%" /></td>
  </tr>
  <tr>
    <td align="center" colspan="2"><b>System, Task Manager Replacement & AI MCP Settings</b></td>
  </tr>
  <tr>
    <td colspan="2"><img src="docs/screenshots/settings-system.png" alt="System Settings and MCP" width="100%" /></td>
  </tr>
</table>

</details>

## Highlights

- **Ultra-Lightweight & Portable**: Single self-contained executable with zero runtime dependencies (no .NET, Electron, or WebView2). Opens instantaneously even under heavy system load.
- **Native Fluent 2 UI**: Built with [KerneTile](https://github.com/Laster-dev/KerneTile), supporting **Mica**, **Mica Alt**, **Acrylic**, dark/light themes, 8 built-in UI languages, and zero-GPU software fallback for Windows Server / RDP.
- **100% Native Metric Parity**: Directly queries Windows native kernel, D3DKMT, IP Helper, and SRUM APIs so CPU, memory, disk, network, GPU/NPU, and App History numbers match Windows Task Manager.
- **Complete Hardware Performance Suite**:
  - **CPU**: Overall & per-logical-processor graphs, kernel times, P-Core / E-Core topology, and EMI package power.
  - **Memory**: Live composition bar (in-use, modified, standby, free) + Standby List memory purge.
  - **Disk**: NVMe/SSD/HDD active time, read/write throughput, response time, and SMART temperature.
  - **Network**: Active physical & virtual adapters (Wi-Fi SSID & signal strength, Ethernet, VMware, etc.) with IPv4/IPv6.
  - **GPU & NPU (AI PC)**: Native D3DKMT multi-engine monitoring (3D, Copy, Video Decode/Encode, Compute) + **MCDM Compute-Only NPU** support for Intel Core Ultra / AMD Ryzen AI / Snapdragon X.
  - **Battery & Power Plans**: Real-time charge/power/health telemetry + one-click **Windows Power Plan switching** from both the Battery menu and System Tray.
  - **Bluetooth**: Pure Win32 (`bthprops.cpl` + PnP) local radio status, scrollable paired/connected Classic & BLE device list with live **battery percentage**, copy MAC, and remove device—with zero WinRT overhead.
- **Power-User Tools Built In**:
  - **Per-Process Live Monitor**: Right-click any process to open a dedicated live tab tracking real-time CPU/Memory/GPU charts, ETW File I/O, Network & DNS activity, threads, and loaded modules.
  - **File Lock Inspector**: Drag & drop any locked file to instantly identify which process holds the handle and resolve it.
  - **WSL Process Monitor**: Inspect running WSL distributions and Linux processes over `AF_HYPERV`.
  - **5-Level Run New Task**: Synced with Windows `Win + R` MRU history, supporting Low, Standard, Administrator, `SYSTEM`, and `TrustedInstaller` privilege levels.
  - **CLI & AI MCP Server**: The same `KTaskManager.exe` supports `--summary --json`, `--performance`, and a local stdio **Model Context Protocol (MCP)** server so AI assistants can diagnose system bottlenecks directly.

## Comparison

| Dimension | **KTaskManager** | **Windows Task Manager** | **Argus** | **Process Explorer / System Informer** |
| --- | --- | --- | --- | --- |
| **Footprint** | **Single portable `.exe`, ultra-low RAM, optional zero-GPU** | Built-in | High RAM (200 MB+ typical) | Lightweight, classic Win32 UI |
| **UI & Fluidity** | **Native Fluent 2 (Mica / Mica Alt / Acrylic), 60+ fps** | Basic Mica, occasional stutter | Modern native UI | Classic dense tables |
| **Native Metric Parity** | **100% aligned (including SRUM App History)** | Baseline | Custom metrics | Kernel-focused metrics |
| **Built-in Extras** | Per-process ETW monitor, File Lock Inspector, NPU & Bluetooth, WSL, 5-level elevation, Power Plans, CLI + MCP | Core tabs only | Long-term history, rules, MCP | Deep kernel/handle debugging |

## Keyboard Shortcuts

| Shortcut | Action |
| --- | --- |
| `F5` | Refresh all data immediately |
| `Ctrl + F` | Focus the global search bar |
| `Alt + N` | Open **Run new task** dialog |
| `Space` | Pause / resume live updates |
| `Ctrl` (hold) | Freeze list sorting while clicking |

## Download & System Requirements

Download `KTaskManager-windows-x64.exe` or the native `KTaskManager-windows-arm64.exe` from [GitHub Releases](https://github.com/Laster-dev/KTaskManager/releases) and double-click to run.

- **Minimum OS**: **Windows 10 1607 (Build 14393)** or **Windows Server 2016** and later, on supported 64-bit x64 or ARM64 editions.
- **Recommended OS**: **Windows 11 (22H2+)** for full Mica / Mica Alt / Acrylic materials and Fluent 2 visuals.

<details>
<summary>Build from Source (Developer Guide)</summary>

### Prerequisites
- Windows 10 / 11 (x64)
- Visual Studio 2022 / 2026 (Desktop development with C++ & Windows SDK)
- CMake ≥ 3.20, Ninja

### 1. Minimal-Size Release Build (Clang-CL + Hybrid CRT, matching CI Releases)
Run in a **Visual Studio Developer Command Prompt (`x64`)**:

```bat
cmake -B build-rel -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DBUILD_TESTING=OFF -DKTM_BUILD_CLI=OFF ^
  -DCMAKE_CXX_COMPILER=clang-cl.exe ^
  -DCMAKE_LINKER=lld-link.exe ^
  -DCMAKE_AR=llvm-lib.exe
cmake --build build-rel --target KTaskManager --parallel
```

### 2. MSVC CMake Preset Build (with CLI & Unit Tests)

```bat
cmake --preset win-msvc-release
cmake --build --preset win-msvc-release
ctest --preset win-msvc-release --output-on-failure
```

### 3. Windows ARM64 Release Build

Open a Visual Studio Developer Command Prompt for the `x64_arm64` cross compiler with the Visual Studio LLVM/Clang tools on `PATH`, then run:

```bat
cmake --preset win-clang-arm64-release
cmake --build --preset win-clang-arm64-release
```

### 4. KerneTile UI Framework Development Policy
- **Do NOT edit `third_party/kernetile/` directly** in this repository.
- Any bug fixes or changes to the [KerneTile](https://github.com/Laster-dev/KerneTile) UI framework must be implemented in the sibling upstream `../KerneTile` repository, packaged via `python scripts/amalgamate.py --out dist/amalgamation`, and then synced into `third_party/kernetile/` using only the packaged amalgamation outputs (`kernetile.hpp` / `kernetile.cpp`).

</details>

## Feedback & Community

Found a bug or have a feature request? Feel free to submit an issue on [GitHub Issues](https://github.com/Laster-dev/KTaskManager/issues) or join our QQ group:

- **QQ Group**: `413776582` (KTaskManager)

<img src="docs/assets/qq-group.png" alt="KTaskManager QQ Group QR Code" width="240" />

## Code Signing Policy

Free code signing provided by [SignPath.io](https://signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

- **Committers, Reviewers, and Approvers**: [Laster-dev](https://github.com/Laster-dev)
- **Privacy Policy**: KTaskManager runs completely locally on your device and does not collect, store, or upload any personal data or telemetry.
- **License**: [MIT License](LICENSE)
