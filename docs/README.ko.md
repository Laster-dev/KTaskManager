<div align="center">

# KTaskManager

**Windows 10 / 11을 위한 초경량·고성능 네이티브 Fluent 2 작업 관리자**

[![Build & Release](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml/badge.svg)](https://github.com/Laster-dev/KTaskManager/actions/workflows/release.yml)
[![Latest Release](https://img.shields.io/github/v/release/Laster-dev/KTaskManager?include_prereleases&label=Release)](https://github.com/Laster-dev/KTaskManager/releases)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](../LICENSE)

[English](../README.md) | [简体中文](README.zh-CN.md) | [繁體中文](README.zh-TW.md) | [日本語](README.ja.md) | **한국어**

</div>

---

**KTaskManager**는 C++20으로 작성된 단일 포터블 실행 파일 기반의 현대적인 Windows 작업 관리자입니다. **초저메모리·초저CPU 점유율**, **Windows 11 네이티브 Fluent 2 UI**(Mica / Mica Alt / Acrylic), **기본 작업 관리자와의 100% 지표 일치**를 제공하며 설정에서 `Ctrl + Shift + Esc`를 원클릭으로 대체할 수 있습니다.

## 스크린샷

<table>
  <tr>
    <td align="center"><b>프로세스</b></td>
    <td align="center"><b>성능 모니터링</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/processes.png" alt="프로세스" width="100%" /></td>
    <td><img src="screenshots/performance.png" alt="성능" width="100%" /></td>
  </tr>
  <tr>
    <td align="center"><b>파일 잠금 검사기</b></td>
    <td align="center"><b>5단계 권한 새 작업 실행</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/file-lock.png" alt="파일 잠금 검사기" width="100%" /></td>
    <td><img src="screenshots/run-new-task.png" alt="새 작업 실행" width="100%" /></td>
  </tr>
</table>

<details>
<summary>추가 스크린샷 보기 (앱 기록, 시작 앱, 사용자, 세부 정보, 서비스, 연결, 시스템 및 MCP 설정)</summary>

<table>
  <tr>
    <td align="center"><b>앱 기록</b></td>
    <td align="center"><b>시작 앱</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/app-history.png" alt="앱 기록" width="100%" /></td>
    <td><img src="screenshots/startup.png" alt="시작 앱" width="100%" /></td>
  </tr>
  <tr>
    <td align="center"><b>사용자</b></td>
    <td align="center"><b>세부 정보</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/users.png" alt="사용자" width="100%" /></td>
    <td><img src="screenshots/details.png" alt="세부 정보" width="100%" /></td>
  </tr>
  <tr>
    <td align="center"><b>서비스</b></td>
    <td align="center"><b>연결</b></td>
  </tr>
  <tr>
    <td><img src="screenshots/services.png" alt="서비스" width="100%" /></td>
    <td><img src="screenshots/connections.png" alt="연결" width="100%" /></td>
  </tr>
  <tr>
    <td align="center" colspan="2"><b>시스템 설정 및 AI MCP</b></td>
  </tr>
  <tr>
    <td colspan="2"><img src="screenshots/settings-system.png" alt="시스템 설정 및 MCP" width="100%" /></td>
  </tr>
</table>

</details>

## 주요 기능

- **초경량 포터블**: 별도 런타임 없이 단일 `.exe`로 즉시 실행(.NET / Electron / WebView2 불필요). 고부하 환경에서도 빠르게 열리며 Windows Server용 Zero-GPU 폴백 지원.
- **네이티브 Fluent 2 UI**: [KerneTile](https://github.com/Laster-dev/KerneTile) 기반으로 Mica / Mica Alt / Acrylic, 다크·라이트 테마, 8개 언어 UI 지원.
- **종합 성능 모니터링**:
  - **CPU / 메모리 / 디스크 / 네트워크**: 논리 프로세서 그래프, Standby List 메모리 정리, 디스크 SMART 온도, 물리·가상 네트워크 어댑터 및 IPv4/IPv6.
  - **GPU 및 NPU(AI PC 네이티브 지원)**: D3DKMT 멀티 엔진 모니터링 및 Intel Core Ultra / AMD Ryzen AI / Snapdragon X용 MCDM Compute-Only NPU 지원.
  - **배터리 및 전원 관리 옵션 원클릭 전환**: 실시간 충·방전 전력 및 배터리 수명 확인, 배터리 메뉴 및 시스템 트레이에서 Windows 전원 관리 옵션 즉시 전환.
  - **Bluetooth 장치 모니터링**: 순수 Win32 구현(WinRT 오버헤드 없음)으로 페어링/연결된 클래식·BLE 장치 목록과 배터리 잔량(%) 표시, MAC 복사 및 장치 제거 지원.
- **파워유저 내장 도구**: 프로세스별 실시간 모니터링(ETW 파일 I/O·네트워크/DNS·스레드·모듈), 파일 잠금 검사기(드래그 앤 드롭), WSL 프로세스 모니터링, 5단계 권한 새 작업 실행, CLI JSON 출력 및 AI 에이전트용 로컬 stdio **MCP Server**.

## 다운로드 및 시스템 요구 사항

[GitHub Releases](https://github.com/Laster-dev/KTaskManager/releases)에서 `KTaskManager-windows-x64.exe`를 다운로드해 바로 실행하세요.

- **최소 사양**: Windows 10 1607 (Build 14393) 또는 Windows Server 2016 이상(64-bit x64 전용).
- **권장 사양**: Windows 11 (22H2 이상).

## 피드백 및 커뮤니티

버그 제보나 기능 제안이 있다면 [GitHub Issues](https://github.com/Laster-dev/KTaskManager/issues)에 등록하거나 아래 QQ 그룹에 참여해 주세요:

- **QQ 그룹**: `413776582` (KTaskManager)

<img src="assets/qq-group.png" alt="KTaskManager QQ Group QR Code" width="240" />

## Code Signing Policy

Free code signing provided by [SignPath.io](https://signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

- **Committers, Reviewers, and Approvers**: [Laster-dev](https://github.com/Laster-dev)
- **Privacy Policy**: KTaskManager runs completely locally on your device and does not collect, store, or upload any personal data or telemetry.
- **License**: [MIT License](../LICENSE)
