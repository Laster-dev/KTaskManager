<div align="center">

# KTaskManager

**為 Windows 10 / 11 打造的極致輕量、流暢原生 Fluent 2 工作管理員**

[![Build & Release](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml/badge.svg)](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml)
[![Latest Release](https://img.shields.io/github/v/release/Laster-dev/KTaskManager?include_prereleases&label=Release)](https://github.com/Laster-dev/KTaskManager/releases)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](../LICENSE)

[English](../README.md) | [简体中文](README.zh-CN.md) | **繁體中文** | [日本語](README.ja.md) | [한국어](README.ko.md)

</div>

---

**KTaskManager** 是一款使用 C++20 開發的現代化 Windows 工作管理員：**單一可攜式執行檔、極低記憶體與 CPU 佔用、100% 對齊 Windows 原生工作管理員數據**。無需安裝任何執行階段，可在設定中一鍵接管 `Ctrl + Shift + Esc`。

## 介面預覽

<table>
  <tr>
    <td align="center"><b>單一處理程序檔案讀寫即時監控 (ETW)</b></td>
    <td align="center"><b>單一處理程序執行緒與載入模組</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/process-monitor-fileio.jpg" alt="單一處理程序檔案讀寫即時監控" width="100%" /></td>
    <td><img src="screenshots/process-monitor-threads.jpg" alt="單一處理程序執行緒與載入模組" width="100%" /></td>
  </tr>
</table>

## 核心功能

- **極致輕量免安裝**：單檔綠色執行，零執行階段依賴，高負載下依然秒開，並支援零 GPU 軟體渲染回退。
- **原生 Fluent 2 視覺**：基於 [KerneTile](https://github.com/Laster-dev/KerneTile)，支援 **Mica**、**Mica Alt**、**Acrylic**、深淺色主題與 8 國語言。
- **完整效能監控**：
  - **CPU / 記憶體 / 磁碟 / 網路**：總覽與邏輯核心、記憶體構成條與 Standby List 清理、磁碟 SMART 溫度、實體與虛擬網路介面卡及 IPv4/IPv6。
  - **GPU 與 NPU（AI PC 原生支援）**：D3DKMT 多引擎監控，並原生支援 Intel Core Ultra / AMD Ryzen AI / Snapdragon X 的 MCDM Compute-Only NPU。
  - **電池與電源計劃一鍵切換**：即時充放電功率與健康度，支援從電池右鍵選單與系統匣一鍵切換 Windows 電源計劃。
  - **藍牙裝置監控**：純 Win32 實作（零 WinRT 開銷），可捲動檢視已配對/已連線的經典藍牙與 BLE 裝置及即時電量百分比，支援右鍵複製 MAC 或移除裝置。
- **內建實用工具**：單一處理程序即時監控（ETW 檔案/網路/執行緒/模組）、檔案鎖定檢查器（拖曳即查）、WSL 處理程序監控、五級權限「執行新工作」、CLI JSON 輸出與本地 stdio **MCP Server**。

## 下載與系統需求

請至 [GitHub Releases](https://github.com/Laster-dev/KTaskManager/releases) 下載 `KTaskManager-windows-x64.exe`。

- **最低系統需求**：Windows 10 1607 (Build 14393) 或 Windows Server 2016 以上（僅 64 位元 x64）。
- **建議系統**：Windows 11 (22H2+)。

## Code Signing Policy

Free code signing provided by [SignPath.io](https://signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

- **Committers, Reviewers, and Approvers**: [Laster-dev](https://github.com/Laster-dev)
- **Privacy Policy**: KTaskManager runs completely locally on your device and does not collect, store, or upload any personal data or telemetry.
- **License**: [MIT License](../LICENSE)
