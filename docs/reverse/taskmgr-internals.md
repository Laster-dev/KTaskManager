# Taskmgr.exe 逆向笔记

目标样本：`Taskmgr.exe` 10.0.26100.10021（Win11 24H2 系列）
SHA256：`074e32c349431665095e256f0ee498bc753ebdb78f0e5d7ce58d5379d4460041`
PDB key：`0FF3992F68135DE7CFEE7DA45819BFAA1`（`Taskmgr.pdb`，age=1）

## 0. 符号环境

1. 从 PE 调试目录读出 PDB 的 GUID+age（脚本 `pepdb.py`）。
2. 从微软符号服务器下载：
   `https://msdl.microsoft.com/download/symbols/Taskmgr.pdb/<KEY>/Taskmgr.pdb`
3. 用 dbghelp 的 `SymEnumSymbolsW` 导出全部符号（脚本 `syms.ps1`），得到 78111 条，
   其中函数入口 14784 个。
4. 转成 ceasta 的工程文件 `Taskmgr.exe.ceasta`（`name <VA> <name>`），
   之后所有 `ceasta-cli` 命令自动带符号。

ceasta 名称限制：只能含字母数字和 `_:<>@.$~?`。带空格、括号、逗号、`*&+-[]|` 的会被丢弃，
所以名字里的参数表和模板实参已被裁掉。

## 1. 进程列表怎么取

`WdcQueryProcessInformation` @ `0x140099510`

```
size = ctx->size
status = NtQuerySystemInformation(SystemProcessInformation /*5*/, buf, size, &need)
if (status == STATUS_INFO_LENGTH_MISMATCH)        // 0x18
    ctx->size = (need + 0xFFF) & ~0xFFF           // 按 4KB 向上取整
    return 0x8007007A                             // ERROR_INSUFFICIENT_BUFFER
```

- 只用一次系统调用拿全部进程 + 线程。
- 缓冲区不够时把“需要的字节数”记下来，下一轮按 4KB 对齐重试，不重复猜大小。
- 调用者：`WdcApplicationsMonitor::Update` @ `0x14000B540`（+0x2E7 处）。
- 进程详细信息由 `WdcProcessMonitor::Update` @ `0x14000C850` 填充。

CPU/磁盘/网络百分比不走上面这条路，走性能计数器：

`WdcProcessMonitor::UpdateQuery` @ `0x14009281C`

- 读 `PerfQueryCounterData` 拿到的原始 PERF 结构（`PerfOpenQueryHandle` / `PerfQueryCounterData` / `PerfCloseQueryHandle`）。
- 用实例名匹配 PID，然后 `CalcPercentage(本周期, 上周期, 时间差)`。
- 所以新版本不用 PDH 的 `PdhCollectQueryData` 取进程 CPU，改用更底层的 Perf API（pdh.dll 仍链接，用于其他计数器）。

## 2. 每个进程的信息

`WdcApplicationsMonitor::_SetPropertiesForProcess` @ `0x1400E5DE4` 是写入点。
进程实体结构里已确认的字段：

| 偏移 | 含义 | 来源 |
|---|---|---|
| +0x2B0 | 映像路径（520 字节） | `ResolveImagePath` |
| +0x4B8 | WOW64 状态 | `WdcGetProcessWowStatus` |
| +0x4BC | 关键进程(bool) | `WdcApplicationsMonitor::IsCriticalProcess` |
| +0x4BD | 后台代理/后台传输宿主 | 名字比对 `BackgroundTaskHost.exe`、`BackgroundTransferHost.exe` |
| +0x4BE | 有窗口框架(bool) | `_AddEntryToFrameList` |
| +0x4BF | dllhost 宿主 | `TmSpecialProcesses::IsDllhostPath` |
| +0x4C4 | explorer.exe 特例 | 路径比对 |
| +0x4C8 | 标志位 | bit 0x100000 = 打包应用；bit 0x1000000 = 有应用图标 |
| +0x4E0 | AppID / AUMID | `TmGetAppIDForProcess` → `LoadStateRepositoryApplicationInfo` |
| +0x540 | 窗口框架链表节点 | `_AddEntryToFrameList` |

其余数据在 `WdcProcessMonitor` 里：`GetProcessTimes`、`GetProcessMemoryInfo`（`UpdateProcessMemUsage` @ `0x14008BC1C`）、
`GetGuiResources`（`ProcessSetUserAndGDIObjectCount` @ `0x140090480`）、`OpenProcessToken`/`GetTokenInformation`
（`ProcessSetIsElevated` @ `0x1400AEC14`、`_GetUserNameForSid` @ `0x1400AC194`）、
数字签名/发布者（`ResolveImagePublisher*`）、命令行（`_SetCommandLine`）。
挂起/无响应：`WdcProcessMonitor::HangDetectionThread` @ `0x14008E710`、`UpdateHangStatus` @ `0x14008E7BC`。

## 3. 图标

`WdcApplicationsMonitor::ResolveImageIcon` @ `0x140030DE8`

1. 打包应用（+0x4C8 & 0x1000000）且有 AppID：`TmGetLocalizedLogoPath` 取包内 logo。
2. 否则 `QueueIconRequest` 投递到 `_IconQueueThread` 异步取图标（`_InitIconQueues` 初始化队列）。
3. 失败回退 `_UpdateIcon` / `_SetImmersiveIcon`。

具体来源分三类：

- 窗口图标：`WdcWindowMonitor::UpdateWindowIcon` @ `0x14002E1F0`、`SetWindowIcon`、`AssignNewWindowIcon`。
- 快捷方式/文件图标：`TaskManager::RuntimeIconFactory::GetShortcutIcon` @ `0x140031190`，
  内部唯一一处 `SHGetFileInfoW` 调用（`0x14003137D`）。另有 `LoadIconW`、`LoadImageFileAsIcon`、`LoadResource` 做兜底。
- 硬编码资源图标：`RuntimeIconFactory::LoadResource`（svchost 等）。

默认图标/清空：`UpdateDefaultIconForProcess` @ `0x140030624`、`RuntimeIconFactory::ClearIcon`。

## 4. 应用 / 后台进程 / Windows 进程

判定顺序（按代码调用关系，已确认）：

1. **有窗口框架 → 应用**。`_AddEntryToFrameList` 把进程挂到框架链表，并置 +0x4BE=1。
   窗口从 `EnumWindows`/`EnumDesktopWindows` 来，过滤规则在
   `WdcWindowMonitor::ShouldIncludeDesktopWindow` @ `0x14001B2A8`：
   - `GetWindowLongW(hwnd, GWL_EXSTYLE)` 的 `WS_EX_TOOLWINDOW(0x80) | WS_EX_NOACTIVATE(0x8000000)` 必须为 0；
   - `IsWindowVisible` 必须为真；
   - 之后再查窗口缓存（`WindowHandleCrawler`），间接排除 DWM cloaked 窗口。
   `EnumWindowsProc` @ `0x14008D500` 另外做：`GetWindow(hwnd, GW_OWNER)` 有属主且属主可见 → 跳过；
   挂起的窗口在 +0x3C 置 bit 3。
2. **关键进程 → Windows 进程**。`WdcApplicationsMonitor::IsCriticalProcess` @ `0x1400912F4`：
   - 先查硬编码路径表 `TmSpecialProcesses::IsCriticalProcessPath` @ `0x140091488`（`CompareStringOrdinal` 忽略大小写）；
   - 再 `OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION=0x1000)` 后
     `NtQueryInformationProcess(ProcessBreakOnTermination /*29*/)`，非 0 即关键进程。
   - 另有一类“特殊进程”：`*(int*)(proc+0x5D8)` 在 1..4 时直接算作关键进程（会话/系统宿主）。
3. **其余 → 后台进程**。

硬编码关键进程表 `TmSpecialProcesses::CriticalProcessPaths` @ `0x140577740`，14 项，每项 0x208 字节（UTF-16）：

```
%windir%\system32\winlogon.exe
%windir%\system32\wininit.exe
%windir%\system32\csrss.exe
%windir%\system32\lsass.exe
%windir%\system32\smss.exe
%windir%\system32\services.exe
%windir%\system32\taskeng.exe
%windir%\system32\taskhost.exe
%windir%\system32\dwm.exe
%windir%\system32\conhost.exe
%windir%\system32\svchost.exe
%windir%\system32\sihost.exe
%programfiles%\Windows Defender\msmpeng.exe
%programfiles%\Windows Defender\nissrv.exe
```

`TmSpecialProcesses::_ExpandProcessPaths` @ `0x1400AFCFC` 在启动时把环境变量展开进这张表。

`explorer.exe` 走单独分支（见第 6 节，标志位 0x10）：有子进程或子服务时算“应用”，否则算“Windows 进程”。
`svchost.exe` 没有子项时进“Windows 进程”，挂着多个服务时进“应用”。

## 5. 折叠按钮与子项归属

界面在 `AtmView` 上，三组标题由 `AtmView::UpdateGroupHeaders` @ `0x1400780BC`
循环 3 次创建（`TmGroupHeader_Apps` / `_Windows` / `_Background`）。

**谁显示箭头**：`AtmViewItem::GetIsParent` 读 DirectUI 属性 `IsParent`。
属性由视图在更新子行时设置，判定就是“这一行有子项”。

**子项怎么算**：

- 子进程：`WdcApplicationsMonitor::_AtmUpdateApplicationsChildProcesses` @ `0x1400533AC`
  按父 PID（`InheritedFromUniqueProcessId`）把进程挂到父行；同一组内先排序（`AtmSortList`）。
- 子窗口：`_AtmUpdateApplicationsChildWindows` @ `0x140052C58`。
- 子服务：`_AtmUpdateApplicationsChildServices` @ `0x140053C00`。
- 合并逻辑：`WdcApplicationsMonitor::AtmUpdateChildren` @ `0x140052A10` 和 `_AtmUpdateApplications` @ `0x140037438`。

**“(N)”计数**：`AtmViewItem::UpdateChildCount` @ `0x1400387F0`
用字符串资源 0x909F 和 0xBCE0 拼出带括号的子项数，写进 Name 列和无障碍名称。

**同一应用的多个进程合成一行**：`WdcApplicationsMonitor::GetColumnText` @ `0x140038BD0` 处理列索引 7..11、14，
父行的 CPU/内存是子项求和（`_AddProcessTreeToAggregator` / `_RemoveProcessTreeFromAggregator`）。

结论：箭头 = 该行有子进程 / 子窗口 / 子服务，或同名同 AppID 的进程被合组。
展开后缩进显示的就是这些子项；没有子项就画 `NotExpandableGlyphVisibility`。

## 6. 分类枚举值（已确认）

分组表在 `0x14044C488`，每项 0x10 字节：`int 组号` + `wchar* 标题`。

| 组号 | 标题字符串 | 地址 |
|---|---|---|
| 1 | `TmGroupHeader_Apps` | 0x140313AA8 |
| 2 | `TmGroupHeader_Background` | 0x140313B28 |
| 3 | `TmGroupHeader_Windows` | 0x140313AF8 |

每轮刷新对每个进程调用一次 `WdcApplicationsMonitor::SetProcessItemGroup` @ `0x14004D11C`，
结果写入进程项 `+0x4D0`；视图按这个值把行放进对应分组，父行用 `AtmView::GetParentInTree` 取分组。

按反汇编指令顺序还原（`p` = 进程项，`f = *(u64*)(p+0x4C8)`）：

```
if (f & 0x10) {                    // explorer.exe
    n = *(int*)(p+0x528) + *(int*)(p+0x520);   // 子服务 + 子进程
    return n > 0 ? 1 : 3;
}
if (pid(p+0xF0) == g_ownPid) return 1;  // Task Manager 自己
if (f & 0x4)       return 1;
if (f & 0x4000000) return 2;
if (f & 0x10000)   return 1;
if (*(u8*)(p+0x4BC)) return 3;     // 关键进程
if (*(u8*)(p+0x4BD)) return 2;     // 后台代理
if ((f & 0x200000) && (f & 0x800000)) {
    if (*(int*)(p+0x520) > 0) return 1;                    // 有子进程
    if (p+0x4E0 有 AppID && aumidCount[AppID] > 0) return 1;  // AppID 有窗口
}
return 2;
```

位 23（0x800000）的含义是“这个进程的映像是任务管理器自己”（`TmSpecialProcesses::IsTMPath`）。
所以 `(f & 0x200000) && (f & 0x800000)` 只有 Taskmgr.exe 自己命中，
UWP 应用能进“应用”分组靠的是前面 `f & 0x4`（沉浸式窗口）这一条。

关键地址：

- `g_ownPid` = `0x14057F100`，在 `RunTimeSettings::InitializeSettings+0x2A` 由 `GetCurrentProcessId()` 写入。
  所以任务管理器自己的进程无条件算“应用”。
- `dword_14057F104` 同处由 `ProcessIdToSessionId` 写入，是自己的会话 ID。
- `+0x4BC`（关键进程）、`+0x4BD`（后台代理）由 `_SetPropertiesForProcess` 写入。
- `+0x520/+0x524/+0x528` 由 `_UpdateChildCount` 每轮统计：子进程、子窗口、子服务的数量。

已确认含义的标志位（`bts` 的立即数是位号，`test`/`bt` 的立即数是掩码，别弄混）：

| 掩码 | 含义 | 设置指令与位置 |
|---|---|---|
| 0x10（位 4） | explorer.exe | `or qword [rdi+0x4C8], 0x10`，`ResolveImagePath_Desktop+0x191` |
| 0x10000（位 16） | 侧边栏（Sidebar） | `bts qword [rdi+0x4C8], 0x10`，同一函数 `+0x1B8` |
| 0x1000000（位 24） | 系统设置页 | `bts ..., 0x18`，同一函数 `+0x1D2` |
| 0x2000000（位 25） | 特殊进程类型 1..4 | `bts ..., 0x19`，`UpdateProcess+0x3BB` |
| 0x400（位 10） | 映像名匹配 | `bts ..., 0xA`，`ResolveImageName+0x99` |

### 6.1 四个标志位的写入点（已找到）

这四个标志位都不是用立即数写的，而是把“窗口监视器算出的掩码”整块 OR 进标志字。
全二进制只有两处 `or qword [进程项+0x4C8], reg`：

- `WdcApplicationsMonitor::UpdateProcess` @ `0x140023D28`
- `WdcWindowMonitor::UpdateProcessSubgroup` @ `0x140024663`

| 掩码 | 写入指令 | 何时置位 |
|---|---|---|
| 0x4 | `UpdateProcessSubgroup` 里 `or [p+0x4C8], r8`；r8 来自 `DetermineProcessSubgroupForImmersiveApps` 回写的掩码 | 窗口 band = 1 或 8（沉浸式窗口）：无属主窗口写 4，有属主/托管窗口写 8 |
| 0x200000 | `UpdateProcess` 里 `or [p+0x4C8], rcx`；rcx = `TmCheckImmersiveProcess` 返回值 | 沉浸式类型 2。同一函数还会写 0x400000（类型 0）和 0x100000（类型 1） |
| 0x4000000 | `ResolveImagePath_Desktop` 里 `bts qword [rdi+0x4C8], 0x1A` @ `0x140099B5B` | `TmSpecialProcesses::IsPickerHostPath` 为真（选择器宿主） |
| 0x800000（位 23） | 任务管理器自己 | `ResolveImagePath_Desktop+0x2A` @ `0x140099AE6`：`bts qword [rdi+0x4C8], 0x17`，条件是 `TmSpecialProcesses::IsTMPath`（映像 = `%WINDIR%\System32\Taskmgr.exe` 或 `SysWow64`） |

另外两个由同一机制写入的位：

- `0x8000000`（位 27）：`DetermineProcessSubgroup` 默认输出该掩码，普通桌面窗口都会带上。
- `0x400000`（位 22）：窗口 band 为 0x10 或 2 时输出。

`DetermineProcessSubgroup` @ `0x140023780` 的完整输出：

```
mask = 0x8000000                       // 默认
band = GetWindowBand(hwnd)
if (band == 0x10 || band == 2) mask = 0x400000
if (band == 0x0D) mask = 8
if ((band == 1 || band == 8) && 窗口属于沉浸式应用) mask = 4 或 8
```

### 6.2 分类的第二段：沉浸式应用提升

`SetProcessItemGroup` 前半段算完组号后，在 `0x14004D3D0` 还有一段“提升”逻辑：

```
if (IsMsEdgeSpartanProcess(image)) 跳过
if (p+0x4BD) 跳过                  // 后台代理
if (f & 0x10) 跳过                 // explorer
if (f 的位 23) 跳过                // 任务管理器自己（见 6.3）
if ((f & 0x300000) == 0) 跳过      // 必须有沉浸式标记
if (!(f & 8) && group == 2 && p+0x4F0 == 0) {
    ResolveImagePath_Desktop(p);
    _GetFriendlyNameFromVersionInfo(p);
}
// 之后只保留组 1 和 2：group - 1 必须 <= 1
```

所以一个“有沉浸式窗口、但还没绑定 AUMID”的进程，会在这里补出映像路径和友好名，再重新分组。

### 6.3 位 23 的版本对照（已确认）

本机的 WinSxS 里保存了几个构建，可以直接对比同一个字节模式（`0F BA ?? C8 04 00 00 17`）：

| 构建 | 位 23 的写入点 |
|---|---|
| 10.0.26100.6 | 找不到（flags 偏移不同，未确认） |
| 10.0.26100.9871 | `sub_140099FF4+0x176` @ `0x14009A16A` |
| 10.0.26100.10021（样本） | `ResolveImagePath_Desktop+0x2A` @ `0x140099AE6` |
| 10.0.26100.10137 | `sub_140099970+0x176` @ `0x140099AE6` |

三个构建里判定链一样（`ResolveImagePath_Desktop`）：

```
if (TmSpecialProcesses::IsTMPath(p))        // 映像 = %WINDIR%\System32\Taskmgr.exe 或 SysWow64
    bts [p+0x4C8], 0x17                      // 位 23：任务管理器自己
else if (TmSpecialProcesses::IsExplorerPath(p))
    or  [p+0x4C8], 0x10                      // 位 4：explorer
else if (会话是自己 && IsSidebarPath(p))
    bts [p+0x4C8], 0x10                      // 位 16：侧边栏
```

所以位 23 不是遗留：它就是“这个进程的映像是 Task Manager”。
先前笔记里“没有写入点”的说法来自只搜了 `bts` 的一部分形式（参数是 `eax` 而不是寄存器对）。

父行的组号还会被修正一次：`_SetAggregatorItemGroup` @ `0x14008D87C` 遍历 `+0x5B0` 的子项链表，
取子项组号的最小值写回 `+0x4D0`，然后把父行挂到 monitor `+0x68` 的待移动链表。

## 7. 同名多进程的合并键（已确认）

**已确认的合并键是 AUMID（窗口的应用标识），不是进程名。**

- 映射表在 monitor `+0x3888`：`unordered_map<wstring, Entry>`，`Entry+0x30` 是 int 计数，
  整体用 `+0x3860` 的临界区保护。
- 计数由 `WdcWindowMonitor::UpdateWindowAUMID` @ `0x14006479C` 维护：
  `IncrementWindowAUMIDCount` @ `0x140189348` / `DecrementWindowAUMIDCount` @ `0x140188378`。
  它数的是**窗口**，不是进程。
- 进程这一侧的 AppID 存在 `+0x4E0`，由 `TmGetAppIDForProcess` @ `0x14005579C` 写入
  （`WdcSafeOpenProcess` + `CallerIdentity::GetProcessAppId`）。
- 判定只看“这个 AUMID 当前有没有窗口”。有窗口，同 AUMID 的进程就进“应用”分组。

进程合成一行靠聚合行（aggregator）：

- `_CreateAggregatorForRootProcess` @ `0x140045CF4` 造一条虚拟进程项：`+0x598 = 1`，
  置标志位 bit31，分配自己的 id，拷友好名/发布者/图标。
- CPU、内存、磁盘、网络在 `_AddProcessTreeToAggregator` / `_RemoveProcessTreeFromAggregator` 里求和。
- 组号由上面的 `_SetAggregatorItemGroup` 决定。

没有 AUMID 的同名进程不会按名字合并。它们按父子关系挂在父行下：

| 链表 | 偏移 | 计数写回 | 填充函数 |
|---|---|---|---|
| 子进程 | +0x530 | +0x520 | `_AtmUpdateApplicationsChildProcesses` |
| 子窗口 | +0x550 | +0x524 | `_AtmUpdateApplicationsChildWindows` |
| 子服务 | 另计 | +0x528 | `_AtmUpdateApplicationsChildServices` |
| 窗口框架 | +0x540 | — | `_AddEntryToFrameList` |

结论：两条合并路径。同一 AUMID → 合成一个应用行；同一父进程 → 作为子行缩进。
进程名相同但两条都不满足时，各占一行。

## 8. 展开状态怎么保存（已确认）

状态只存在 DirectUI 元素上，不写配置。

- 每行有一个 `TmExpando` 子元素（DirectUI 的 `Expando` / `Expandable`）。
- 读：`AtmViewItem::IsExpanded` @ `0x1400D563C`：先看行 `+0xF8`（是否可展开），
  再 `FindDescendent(L"TmExpando")`，然后 `Expandable::GetExpanded`。
- 写：`AtmView::_ExpandViewItemExpando` @ `0x140172820`：
  `Expandable::SetExpanded`，同步 `ViewExpandoButtonImage` 的选中态，再发 UIA `ExpandCollapse` 属性变更事件。
- 箭头本身：`AtmViewItem::SetIsParent` @ `0x1400763F8` 写 DirectUI 属性 `off_14044E2E0`（IsParent）。
  父行在 `CreateParentViewItemFromData` 里固定写 `SetIsParent(item, 1)`；
  子行在 `CreateChildViewItemFromData` 里固定写 `SetIsParent(item, 0)`，所以子行永远没有箭头。
- 不持久化：`PersistentSettings::RetrievePersistentSettingsMembers` / `UserSettingsToJson` 里没有展开字段，
  注册表也没有。重启 Task Manager 后全部回到折叠。
- 刷新时保留：视图项有缓存（`AtmViewItemCache::AddItem` @ `0x14005D830`、
  `ViewItemCache::CacheOrDestroyViewItem`），同一行对象被复用，DirectUI 状态跟着保留。
- 丢失时机（已查全）：

  | 步骤 | 函数 | 做什么 |
  |---|---|---|
  | 1 | `AtmView::ResetView` @ `0x14005C74C` | 清空列表、结束列宽拖动；调用者：`TmPage::OnNavigateAway`、`WdcMonitor::_InformOldTabNavigateAway`、`WdcAppHistoryMonitor::UpdateView` |
  | 2 | `_RemoveAllParentItemsFromList` | 把父行从列表拆下 |
  | 3 | `_CacheOrDestroyViewItemsAll` @ `0x14005CEC8` | 对三个分组（循环 3 次：应用/后台/Windows）逐个元素处理 |
  | 4 | `ViewItemCache::CacheOrDestroyViewItem` @ `0x14005D228` | 数据项还在 → `AtmViewItemCache::AddItem` 放回缓存（元素保留）；数据项没了 → `ViewItemCache::DestroyElement` 销毁元素 |
  | 5 | `AtmViewItem::CreateFromResource+0x1A9` | 行重建时调用 `ResetCachedProperties`，先 `FindDescendent(L"TmExpando")`，再 `Expandable::SetExpanded(false)` |

  `AtmViewItem::ResetCachedProperties` @ `0x1400728C8` 在 `xrefs` 里只有一个调用点：`CreateFromResource+0x1A9`，
  `rdx == 2` 和 `rdx != 2` 两个分支都做 `SetExpanded(false)`，
  差别只在选中态、鼠标悬停和 `TmStatusIcon` / `TmIsolationIcon` 的可见性。
  所以结论：切换标签页（`OnNavigateAway` → `ResetView`）、行被销毁后重建，展开状态就没了。
- “全部展开 / 全部折叠”就是对每个行调同一个 `_ExpandViewItemExpando`。

## 9. 复现用最小 API 清单

```
进程列表      NtQuerySystemInformation(SystemProcessInformation)
窗口          EnumWindows / EnumDesktopWindows + GetWindow(GW_OWNER)
              + IsWindowVisible + GWL_EXSTYLE(TOOLWINDOW|NOACTIVATE) + DWMWA_CLOAKED
关键进程      IsProcessCritical（或 NtQueryInformationProcess 类 29）+ 上面 14 条路径
用户名        OpenProcessToken + GetTokenInformation(TokenUser/TokenElevation)
内存          GetProcessMemoryInfo
CPU 时间      GetProcessTimes（差分）
CPU/IO 百分比 PerfQueryCounterData（或 PDH）
图标          窗口图标 → 通知区图标 → SHGetFileInfo / IShellItemImageFactory
包信息        GetPackageFullName / GetApplicationUserModelId / ParseApplicationUserModelId
树            InheritedFromUniqueProcessId
```

## 10. 假进程行：没有 PID、右键没有属性（已确认）

进程列表里“系统中断”这类行不是系统里的进程，是任务管理器自己造的。
做法是 `.data` 里预置一块“进程记录”结构，每次刷新前把 PID 字段（记录 +0x50）写好，
再当普通记录传给同一个更新函数。

| 假记录 | PID 字段 | 送给谁 | 写入点 |
|---|---|---|---|
| `0x140585B70` | `0x140585BC0` = 1 | `WdcProcessMonitor::UpdateProcess` | `0x14000CB3E`（每次刷新） |
| `0x140585A70` | `0x140585AC0` = -2 | `WdcProcessMonitor::UpdateProcess` | `0x14000CB9B`（feature `59416109`） |
| `0x140585840` | `0x140585890` = 1 | `WdcApplicationsMonitor::UpdateProcess` | `0x14000BBED`（每次刷新） |
| `0x140585740` | `0x140585790` = -2 | `WdcApplicationsMonitor::UpdateProcess` | `0x14000BC37`（feature `59416109`） |

`WdcProcessMonitor::Update` 和 `WdcApplicationsMonitor::Update` 各只有三个调用点：
一个正常遍历快照数组，另两个就是上表的假记录。

判定函数：

- `IS_FAKE_PID` @ `0x1400EB700`：`pid == 1`；feature `59416109` 打开时再加 `pid == -2`。
  全二进制没有第三个假 PID。
- `IsMetaPID` @ `0x1400EC91C`：假 PID，或者 `(pid & 0xFFFFFFFB) == 0`（即 0 和 4）。
  0（空闲）和 4（System）是真记录，但按“元进程”对待：
  `WdcGetProcessWowStatus`、`WdcGetProcessArchitecture` 直接返回空，所以平台/位数列为空。
- `HasDisabledOperations` @ `0x1400EB78C`：功能开时对 `pid == 4`、`pid <= 1`、`pid == -2` 返回“禁用”，
  更新时给行状态 `+0x340` / `+0x360` 置 `0x10000` 位。
- 右键菜单 `TmCommandBar::_ItemSpecificMenuItemShowCB` @ `0x14001A4DBC`：
  菜单项状态里 `state & 0x60000` 命中时，把“属性”“结束任务”等项隐藏或禁用。
  这就是没有属性的原因。

### 10.1 这三行的显示名（已确认）

名字不在 exe 里，走 `taskmgr.exe.mui` 的字符串资源。代码调 `WdcStringMap::LoadStringW`
（内部 `LoadStringW`，`WdcLoadString` @ `0x14003D0xx`）。

| PID | 名字资源 | 名字 | 描述资源 | 描述 | 取名字的地址 |
|---|---|---|---|---|---|
| 1 | `0x7E5E` | 系统中断 | `0x7E5F` | 延迟过程调用和中断服务例程 | `ResolveImageName+0x4E` @ `0x14019275E`；`WdcApplicationsMonitor::UpdateProcess+0x5EF` @ `0x140023FA7`（先 `cmp r14d, 1`） |
| 0 | `0x7E60` | 系统空闲进程 | `0x7E61` | 处理器空闲时间百分比 | `ResolveImageName+0x25F` @ `0x14019296F`（先比 `[entry+0xB0] == 0.0`） |
| -2 | `0xBD30` | 临时进程 | `0xBD31` | 归因于短期进程的 CPU 使用率 | `ResolveImageName+0x18C` @ `0x14019289C`；`UpdateProcess+0x66A` @ `0x140024022`（先 `cmp r14d, -2` + feature `59416109`） |

`entry+0xB0` 存的是 PID 的 double 形式（-2 比较的常量 `0x140328A20` = 4294967294.0）。

exe 里另有一份英文副本 `L"System interrupts"` @ `0x140317A28`，只给应用历史记录用
（`_GetResIdFromMappingID` 把它映射到 0x7E5E）。

所以“临时进程”就是 PID -2 那条假记录，feature `59416109` 打开时才出现。

## 11. 行里的数字从哪来（已确认）

假记录的字段基本是零，但 PID 1 那条有一个数据源：

- `WdcProcessMonitor::Update` @ `0x14000CA9F` 每轮调 `WdcGetDpcIsrCycleTime(&unk_140585B88)`，
  `0x140585B88` 就是记录 `0x140585B70` 的 `+0x18`（`CycleTime`）。
- `WdcGetDpcIsrCycleTime` @ `0x1400B0F90`：对每个处理器组调
  `GetProcessorSystemCycleTime(组号, 缓冲, &大小)`，把缓冲里每项加起来，结果写回。
  这是内核给的 DPC / ISR（延迟过程调用和中断服务例程）周期数总和。
- CPU 百分比仍由通用公式算：周期差分 / 经过时间 / 逻辑处理器数。这就是“系统中断”那一行的 CPU 来源。
- 工作集、I/O、句柄这些没有来源：记录里对应字段是零，`IS_FAKE_PID` 成立的路径也跳过了打开进程的步骤。
- PID -2 那条记录（`0x140585A70`）的 `+0x18` 是 `0x140585A88`，全二进制没有写入点。
  记录整块也是零：`.data` 的 raw 数据只覆盖到 RVA `0x57F000`，而 `0x585A70` 在后面的零填充区
  （`.data` 的 virtual size 到 `0x588850`），加载时全为零。所以“临时进程”那一行的 CPU 算出来是差值为 0 → 显示 0；内存、线程数、句柄同理。
  它只是个占位行，说明文字写的“短期进程的 CPU”在本构建里没有数据源。

真行的数据源：

1. **一次系统快照**。`WdcQueryProcessInformation` @ `0x140099510` 调
   `NtQuerySystemInformation(5, ...)`（`SystemProcessInformation`），拿到全部进程的
   `SYSTEM_PROCESS_INFORMATION` 数组。`WdcProcessMonitor::Update` 顺序遍历它，
   每条调一次 `WdcProcessMonitor::UpdateProcess`。
2. **记录里的字段**（x64 布局）：

   | 偏移 | 字段 |
   |---|---|
   | +0x04 | 线程数 |
   | +0x08 | 专用工作集（WorkingSetPrivateSize） |
   | +0x28 | 用户时间 |
   | +0x30 | 内核时间 |
   | +0x40 | 映像名（UNICODE_STRING） |
   | +0x50 | PID |
   | +0x78 | 虚拟大小 |
   | +0x88 | 峰值工作集 |
   | +0x90 | 工作集 |
   | +0x100 | 线程数组，每项 0x50 字节 |

3. **内存列**：`WdcProcessMonitor::UpdateProcessMemUsage` 直接取上面的字段，`>> 10` 把字节换成 KB，
   写进行对象的 `+0x1D0`（工作集）、`+0x1F0`、`+0x210` 等槽位。
4. **CPU 百分比**：每行调 `CALC_PROCESSOR_CYCLE` @ `0x140094034`，参数是
   行里上次的 `CycleTime`（`entry+0x798`）和记录里的 `CycleTime`（`rec+0x18`）——
   也就是周期数差值，再除以经过时间、除以逻辑处理器数
   （`RunTimeSettings::GetProcessorDetailsLogicalCount`）。
   假记录 PID 1 的 `CycleTime` 由 `WdcGetDpcIsrCycleTime` 用 `GetProcessorSystemCycleTime` 填入；
   PID -2 没有写入点，差值恒为 0。
5. **磁盘、网络、GPU**：走计数器接口，不走在快照里。
   PCW 一组：`PcwCreateQuery` / `PcwAddQueryItem` / `PcwCollectData`（`WdcProcessMonitor::UpdateQuery` 里收数据）；
   PDH 一组：`PdhAddCounterW` / `PdhGetFormattedCounterArrayW`。

## 12. 还没逆向的部分

### 已查清

进程列表、项字段、图标、三类分组、折叠与展开（含缓存失效的完整链路）、合并键、假进程行、
行内数字的来源、假行的显示名（资源 ID 0x7E5E / 0x7E60 / 0xBD30）、
“临时进程”的身份（PID -2）与它的零数据、位 23 的含义与三个构建的对照。

### 查到一半 / 有疑点

- 目前没有。上面的四项全部结案。

### 完全没查

- **启动标签页**：影响评级（StartupImpact）怎么算、注册表 Run 键与启动文件夹的扫描。
- **服务标签页**：SCM 枚举、启动/停止服务的调用链。
- **性能标签页**：曲线图的采样与绘制、CPU 每核/每逻辑处理器的布局、GPU 引擎拆分。
- **应用历史记录标签页**：CPU/网络计时的累计与过期（`DataExpire`）、映射 ID 表。
- **用户标签页**：会话枚举与注销。
- **效率模式 / EcoQoS**：`UpdateEcoMode` 的判定与置位。
- **挂起进程、结束任务、创建转储**：整条操作链和权限失败时的提示。
- **进程优先级、CPU 相关性、实时优先级**的修改接口。
- **设置持久化**：`PersistentSettings` 的 JSON 格式、注册表位置、刷新间隔等字段清单。
- **DirectUI 布局**：列定义、排序、筛选、搜索框、暗色模式。
- **窗口图标缓存**与通知区图标扫描的完整时序。
- **AUMID 计数表的清理时机**（只定位了增减两个函数）。

## 8. 与当前实现（KTaskManager 0.3.x）的逐项对比

对比对象：`core/src/process_collector.cpp`、`core/src/query.cpp`。

### 8.1 数据获取

| 项目 | 原版 Taskmgr | KTaskManager |
|---|---|---|
| 进程枚举 | `NtQuerySystemInformation(SystemProcessInformation)` 单次调用，缓冲区按 4KB 增长 | 相同做法，`get_nt_query_sys_info()` + 4KB 对齐重试 |
| CPU% | Perf 计数器 + `CalcPercentage(本周, 上周, 时间差)` | `PerfOpenQueryHandle`/`PerfQueryCounterData` 取 CycleTime，`compute_cycle_cpu_percent()` 按系统总周期算 |
| System Interrupts | `WdcGetDpcIsrCycleTime`（`GetProcessorSystemCycleTime`） | 相同，写进 PID 1 的假进程行 |
| 映像路径 | `ResolveImagePath`（含 PPL 回退） | `QueryFullProcessImageNameW` + PPL/拒绝访问回退 |
| 关键进程 | 14 条硬编码路径 + `NtQueryInformationProcess(ProcessBreakOnTermination)` | 相同（`is_critical_process_path` + `query_process_break_on_termination`） |
| 电源使用 | WorkUnit 计数器（`WorkUnitConsumer`，WorkUnitKind 1000..1024 等） | **不同**：`estimate_power_usage()` 用 CPU/GPU/磁盘加权打分分档 |

结论：进程枚举、CPU%、关键进程判定是同一条路。**电源使用级别是估算，不是原版的 WorkUnit 计数器**，这是已知的取数差异。

### 8.2 分组与合并

原版：
- 同一应用的多个进程靠 aggregator 合并，合并键是 **AUMID（窗口的应用标识）**，映射表 `monitor+0x3888`，数的是窗口数。
- 父行组号 `_SetAggregatorItemGroup` 会取 `+0x5B0` 子项组号的**最小值**回写。
- 聚合父规则：子进程创建时间必须晚于父；同映像名直接挂父；不同映像名只有子进程没有可见窗口才挂父。

当前实现：
- 合并键是 **package key（包族/AUMID），无包时退化为 `tree:<root_pid>`**，同一 key 归一行。
- 聚合父规则已按同一条判断移植（`create_time_100ns` 先后、同映像名、子进程无可见窗口、打包父不吸收未打包子）。
- **差异**：父行组号直接取主进程的组号，没有"取子项最小值"这一步。父子进程被分到不同组时，父行可能和原版不同组。

### 8.3 应用 / 后台进程 / Windows 进程

判定链（`SetProcessItemGroup` §6）已经逐条对齐：

```
explorer → 自身 PID → 窗口框架(0x4) → 选择器宿主(0x4000000)
        → 侧边栏(0x10000) → 关键进程 → 后台代理 → AUMID 有窗口 → 后台
```

差异有两处：

1. **自身判定**：原版用标志位 23（映像 = Taskmgr.exe），当前实现直接比 `pid == own_pid_`。只有用户把 KTaskManager.exe 改名成别的映像时才会有区别。
2. **沉浸式提升（§6.2）**：原版在算完组号后还有一段补映像路径 / 友好名再重新分组的逻辑，当前实现没有这段，改由 AUMID 窗口计数在第一步就决定。

### 8.4 窗口识别

`process_collector.cpp` 已实现原版 `ShouldIncludeDesktopWindow` 的同一套过滤：

- `WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE` 必须为 0；
- `IsWindowVisible` 必须为真；
- 有属主且属主可见 → 跳过；
- `DWMWA_CLOAKED` 非零 → 跳过；
- `GetWindowBand` 区分桌面 / 沉浸式窗口，用于窗口框架标志。

差异：原版用 `WindowHandleCrawler` 缓存间接排除被 cloaked 的窗口，当前实现每次刷新都直接查 DWM 属性。结果更准，开销更大。

### 8.5 尚未验证

- 分组标题 "(N)" 的子项计数是否与原版一致（子进程 + 子窗口 + 子服务三项相加）。
- 多会话 / 远程会话下的进程归属。
- 服务宿主的子服务折叠数量。
