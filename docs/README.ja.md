<div align="center">

# KTaskManager

**Windows 10 / 11 向けの超軽量・高速なネイティブ Fluent 2 タスクマネージャー**

[![Build & Release](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml/badge.svg)](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml)
[![Latest Release](https://img.shields.io/github/v/release/Laster-dev/KTaskManager?include_prereleases&label=Release)](https://github.com/Laster-dev/KTaskManager/releases)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](../LICENSE)

[English](../README.md) | [简体中文](README.zh-CN.md) | [繁體中文](README.zh-TW.md) | **日本語** | [한국어](README.ko.md)

</div>

---

**KTaskManager** は C++20 で開発された、単一実行ファイル・依存ゼロのモダンな Windows タスクマネージャーです。**極めて低いメモリ・CPU 消費**、**Windows 11 ネイティブ Fluent 2 UI**（Mica / Mica Alt / Acrylic）、**標準タスクマネージャーとの 100% 数値一致**を両立し、設定から `Ctrl + Shift + Esc` をワンクリックで置き換えられます。

## スクリーンショット

<table>
  <tr>
    <td align="center"><b>プロセス一覧</b></td>
    <td align="center"><b>パフォーマンス監視</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/processes.png" alt="プロセス" width="100%" /></td>
    <td><img src="screenshots/performance.png" alt="パフォーマンス" width="100%" /></td>
  </tr>
  <tr>
    <td align="center"><b>ファイルロック調査</b></td>
    <td align="center"><b>5 段階権限での新規タスク実行</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/file-lock.png" alt="ファイルロック調査" width="100%" /></td>
    <td><img src="screenshots/run-new-task.png" alt="新規タスク実行" width="100%" /></td>
  </tr>
</table>

<details>
<summary>その他のスクリーンショット（アプリの履歴、スタートアップ、ユーザー、詳細、サービス、接続、システム・MCP 設定）</summary>

<table>
  <tr>
    <td align="center"><b>アプリの履歴</b></td>
    <td align="center"><b>スタートアップ</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/app-history.png" alt="アプリの履歴" width="100%" /></td>
    <td><img src="screenshots/startup.png" alt="スタートアップ" width="100%" /></td>
  </tr>
  <tr>
    <td align="center"><b>ユーザー</b></td>
    <td align="center"><b>詳細</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/users.png" alt="ユーザー" width="100%" /></td>
    <td><img src="screenshots/details.png" alt="詳細" width="100%" /></td>
  </tr>
  <tr>
    <td align="center"><b>サービス</b></td>
    <td align="center"><b>接続</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/services.png" alt="サービス" width="100%" /></td>
    <td><img src="screenshots/connections.png" alt="接続" width="100%" /></td>
  </tr>
  <tr>
    <td align="center" colspan="2"><b>システム設定 & AI MCP</b></td>
  </tr>
  <tr>
    <td colspan="2"><img src="screenshots/settings-system.png" alt="システム設定と MCP" width="100%" /></td>
  </tr>
</table>

</details>

## 主な機能

- **超軽量・ポータブル**：単一の `.exe` で動作（.NET / Electron / WebView2 不要）。高負荷時でも瞬時に起動し、Windows Server 向けのゼロ GPU フォールバックにも対応。
- **ネイティブ Fluent 2 デザイン**：[KerneTile](https://github.com/Laster-dev/KerneTile) により Mica / Mica Alt / Acrylic、ダーク・ライトテーマ、8 言語 UI に対応。
- **包括的なパフォーマンス監視**：
  - **CPU / メモリ / ディスク / ネットワーク**：論理プロセッサ表示、Standby List メモリ解放、ディスク SMART 温度、物理/仮想ネットワークアダプターと IPv4/IPv6。
  - **GPU & NPU（AI PC ネイティブ対応）**：D3DKMT マルチエンジン監視に加え、Intel Core Ultra / AMD Ryzen AI / Snapdragon X の MCDM Compute-Only NPU をネイティブサポート。
  - **バッテリー & 電源プラン切替**：リアルタイム充放電・劣化状況に加え、バッテリー右クリックメニューやタスクトレイから Windows 電源プランをワンクリック切替。
  - **Bluetooth デバイス監視**：純 Win32 実装（WinRT 不要）でクラシック Bluetooth / BLE デバイスの接続状態とバッテリー残量（%）を表示し、MAC コピー・デバイス削除に対応。
- **パワーユーザー向け機能**：プロセス別リアルタイム監視（ETW ファイル I/O・ネットワーク/DNS・スレッド・モジュール）、ファイルロック調査（ドラッグ＆ドロップ対応）、WSL プロセス監視、5 段階権限での新規タスク実行、CLI JSON 出力、AI エージェント向けローカル stdio **MCP Server**。

## ダウンロード・動作環境

[GitHub Releases](https://github.com/Laster-dev/KTaskManager/releases) から `KTaskManager-windows-x64.exe` をダウンロードして実行してください。

- **最小環境**：Windows 10 1607 (Build 14393) または Windows Server 2016 以降（64-bit x64 のみ）。
- **推奨環境**：Windows 11 (22H2 以降)。

## フィードバック・コミュニティ

不具合の報告や機能のご要望は、[GitHub Issues](https://github.com/Laster-dev/KTaskManager/issues) または以下の QQ グループまでお寄せください：

- **QQ グループ**：`413776582`（KTaskManager）

<img src="assets/qq-group.png" alt="KTaskManager QQ Group QR Code" width="240" />

## Code Signing Policy

Free code signing provided by [SignPath.io](https://signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

- **Committers, Reviewers, and Approvers**: [Laster-dev](https://github.com/Laster-dev)
- **Privacy Policy**: KTaskManager runs completely locally on your device and does not collect, store, or upload any personal data or telemetry.
- **License**: [MIT License](../LICENSE)
