#include "ktm/process_collector.hpp"
#include "ktm/i18n.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_set>

#include <Windows.h>
#include <Psapi.h>
#include <appmodel.h>
#include <dwmapi.h>
#include <perflib.h>
#include <propkey.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <winternl.h>

namespace ktm {

namespace {

constexpr LONG kStatusInfoLengthMismatch = static_cast<LONG>(0xC0000004L);

// Taskmgr.exe WdcApplicationsMonitor process item flags (+0x4C8)
constexpr uint64_t kFlagWindowFrame   = 0x4ULL;       // bit 2: visible unowned window frame (band 1/8)
constexpr uint64_t kFlagHostedWindow  = 0x8ULL;       // bit 3: owned / hosted window (band 0x0D or owned)
constexpr uint64_t kFlagExplorer      = 0x10ULL;      // bit 4: explorer.exe
constexpr uint64_t kFlagSidebar       = 0x10000ULL;   // bit 16: sidebar.exe in own session
constexpr uint64_t kFlagImmersive1    = 0x100000ULL;  // bit 20: packaged / immersive type 1
constexpr uint64_t kFlagBandSpecial   = 0x400000ULL;  // bit 22: band 0x10 or 2
constexpr uint64_t kFlagTaskMgr       = 0x800000ULL;  // bit 23: Taskmgr.exe itself
constexpr uint64_t kFlagSpecialKernel = 0x2000000ULL; // bit 25: special kernel process (1..4)
constexpr uint64_t kFlagPickerHost    = 0x4000000ULL; // bit 26: PickerHost.exe
constexpr uint64_t kFlagDesktopWindow = 0x8000000ULL; // bit 27: default desktop window mask

struct KtmClientId {
    HANDLE UniqueProcess;
    HANDLE UniqueThread;
};

struct KtmSystemThreadInfo {
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER CreateTime;
    ULONG WaitTime;
    PVOID StartAddress;
    KtmClientId ClientId;
    LONG Priority;
    LONG BasePriority;
    ULONG ContextSwitches;
    ULONG ThreadState;
    ULONG WaitReason;
};

struct KtmSystemProcessInfo {
    ULONG NextEntryOffset;
    ULONG NumberOfThreads;
    LARGE_INTEGER WorkingSetPrivateSize;
    ULONG HardFaultCount;
    ULONG NumberOfThreadsHighWatermark;
    ULONGLONG CycleTime;
    LARGE_INTEGER CreateTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER KernelTime;
    UNICODE_STRING ImageName;
    LONG BasePriority;
    HANDLE UniqueProcessId;
    HANDLE InheritedFromUniqueProcessId;
    ULONG HandleCount;
    ULONG SessionId;
    ULONG_PTR UniqueProcessKey;
    SIZE_T PeakVirtualSize;
    SIZE_T VirtualSize;
    ULONG PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
    SIZE_T PrivatePageCount;
    LARGE_INTEGER ReadOperationCount;
    LARGE_INTEGER WriteOperationCount;
    LARGE_INTEGER OtherOperationCount;
    LARGE_INTEGER ReadTransferCount;
    LARGE_INTEGER WriteTransferCount;
    LARGE_INTEGER OtherTransferCount;
};

static_assert(sizeof(KtmSystemProcessInfo) == 256, "Unexpected KtmSystemProcessInfo layout on x64");
static_assert(sizeof(KtmSystemThreadInfo) == 80, "Unexpected KtmSystemThreadInfo layout on x64");

using NtQuerySystemInformationFn = NTSTATUS(NTAPI*)(
    ULONG SystemInformationClass,
    PVOID SystemInformation,
    ULONG SystemInformationLength,
    PULONG ReturnLength);

using NtQueryInformationProcessFn = NTSTATUS(NTAPI*)(
    HANDLE ProcessHandle,
    ULONG ProcessInformationClass,
    PVOID ProcessInformation,
    ULONG ProcessInformationLength,
    PULONG ReturnLength);

using GetPackageFullNameFn = LONG(WINAPI*)(HANDLE, UINT32*, PWSTR);
using GetAumidFn = LONG(WINAPI*)(HANDLE, UINT32*, PWSTR);
using GetActiveProcessorGroupCountFn = WORD(WINAPI*)();
using GetProcessorSystemCycleTimeFn = BOOL(WINAPI*)(
    USHORT Group,
    PSYSTEM_PROCESSOR_CYCLE_TIME_INFORMATION Buffer,
    PDWORD ReturnedLength);
using GetWindowBandFn = BOOL(WINAPI*)(HWND, PDWORD);

NtQuerySystemInformationFn get_nt_query_sys_info() noexcept {
    static auto fn = reinterpret_cast<NtQuerySystemInformationFn>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
    return fn;
}

NtQueryInformationProcessFn get_nt_query_proc_info() noexcept {
    static auto fn = reinterpret_cast<NtQueryInformationProcessFn>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    return fn;
}

GetPackageFullNameFn get_package_full_name_fn() noexcept {
    static auto fn = reinterpret_cast<GetPackageFullNameFn>(
        ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "GetPackageFullName"));
    return fn;
}

GetAumidFn get_aumid_fn() noexcept {
    static auto fn = reinterpret_cast<GetAumidFn>(
        ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "GetApplicationUserModelId"));
    return fn;
}

// Matches Taskmgr.exe WdcGetDpcIsrCycleTime @ 0x1400B0F90:
// Queries GetProcessorSystemCycleTime for every active processor group and sums all entries.
bool query_dpc_isr_cycle_time(uint64_t& out_cycles) noexcept {
    out_cycles = 0;
    static auto get_group_count = reinterpret_cast<GetActiveProcessorGroupCountFn>(
        ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "GetActiveProcessorGroupCount"));
    static auto get_sys_cycle = reinterpret_cast<GetProcessorSystemCycleTimeFn>(
        ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "GetProcessorSystemCycleTime"));
    if (!get_sys_cycle) {
        return false;
    }

    const WORD group_count = get_group_count ? get_group_count() : 1;
    if (group_count == 0) {
        return false;
    }

    std::vector<uint8_t> buf;
    bool any_ok = false;
    uint64_t total = 0;

    for (WORD g = 0; g < group_count; ++g) {
        DWORD needed = 0;
        if (!get_sys_cycle(g, nullptr, &needed) && ::GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            continue;
        }
        if (needed == 0 || needed > 1024 * 1024) {
            continue;
        }
        if (buf.size() < needed) {
            buf.resize(needed);
        }
        DWORD ret_len = static_cast<DWORD>(buf.size());
        if (!get_sys_cycle(g, reinterpret_cast<PSYSTEM_PROCESSOR_CYCLE_TIME_INFORMATION>(buf.data()), &ret_len)) {
            continue;
        }
        const std::size_t count = ret_len / sizeof(SYSTEM_PROCESSOR_CYCLE_TIME_INFORMATION);
        const auto* entries = reinterpret_cast<const SYSTEM_PROCESSOR_CYCLE_TIME_INFORMATION*>(buf.data());
        for (std::size_t i = 0; i < count; ++i) {
            total += entries[i].CycleTime;
        }
        any_ok = true;
    }

    out_cycles = total;
    return any_ok;
}

// Matches Microsoft::ProjectReunion::PerfCounterConsumer + WorkUnitConsumer::GetUpdatedWorkUnits:
// CounterSet GUID {dd36a036-c923-4794-b696-70577630b5cf} published by Edge, WebView2, Copilot.
// Instance name format (TokenizeString @ 0x14002B33C, delimiter '|'):
//   <prefix>|<id>|<pid>|<kind>|<title>
struct WorkUnitInfo {
    uint32_t kind = 0;
    std::string title;
};

constexpr GUID kWorkUnitCounterSetGuid = {
    0xdd36a036, 0xc923, 0x4794, {0xb6, 0x96, 0x70, 0x57, 0x76, 0x30, 0xb5, 0xcf}
};

HANDLE open_work_unit_query() noexcept {
    HANDLE q = nullptr;
    if (::PerfOpenQueryHandle(nullptr, &q) != ERROR_SUCCESS || !q) {
        return nullptr;
    }
    // PERF_COUNTER_IDENTIFIER (0x28 bytes) + L"*\0" (4 bytes) padded to 8-byte boundary = 0x30 bytes.
    struct alignas(8) WildcardCounterId {
        PERF_COUNTER_IDENTIFIER id;
        wchar_t instance_name[4];
    } req{};
    req.id.CounterSetGuid = kWorkUnitCounterSetGuid;
    req.id.Status = 0;
    req.id.Size = sizeof(WildcardCounterId);
    req.id.CounterId = PERF_WILDCARD_COUNTER;
    req.id.InstanceId = 0xFFFFFFFFu;
    req.id.Index = 0;
    req.id.Reserved = 0;
    req.instance_name[0] = L'*';
    req.instance_name[1] = L'\0';

    if (::PerfAddCounters(q, &req.id, sizeof(req)) != ERROR_SUCCESS || req.id.Status != ERROR_SUCCESS) {
        ::PerfCloseQueryHandle(q);
        return nullptr;
    }
    return q;
}

void close_work_unit_query(HANDLE& q) noexcept {
    if (q) {
        ::PerfCloseQueryHandle(q);
        q = nullptr;
    }
}

bool parse_work_unit_instance_name(std::wstring_view inst, uint32_t& out_pid, uint32_t& out_kind, std::string& out_title) {
    // Format: <prefix>|<id>|<pid>|<kind>|<title>
    std::size_t sep[4]{};
    std::size_t pos = 0;
    for (int i = 0; i < 4; ++i) {
        std::size_t f = inst.find(L'|', pos);
        if (f == std::wstring_view::npos) {
            return false;
        }
        sep[i] = f;
        pos = f + 1;
    }
    auto parse_u32 = [](std::wstring_view sv, uint32_t& val) -> bool {
        if (sv.empty() || sv.size() > 10) return false;
        uint64_t acc = 0;
        for (wchar_t ch : sv) {
            if (ch < L'0' || ch > L'9') return false;
            acc = acc * 10 + static_cast<uint64_t>(ch - L'0');
            if (acc > 0xFFFFFFFFULL) return false;
        }
        val = static_cast<uint32_t>(acc);
        return true;
    };

    const std::wstring_view pid_sv = inst.substr(sep[1] + 1, sep[2] - (sep[1] + 1));
    const std::wstring_view kind_sv = inst.substr(sep[2] + 1, sep[3] - (sep[2] + 1));
    const std::wstring_view title_sv = inst.substr(sep[3] + 1);
    if (title_sv.empty()) {
        return false;
    }
    if (!parse_u32(pid_sv, out_pid) || out_pid == 0) {
        return false;
    }
    uint32_t raw_kind = 0;
    if (!parse_u32(kind_sv, raw_kind) || raw_kind == 0) {
        return false;
    }
    // Exact TaskManager::DataSources::internal::GetTranslatedUnitKind @ 0x14002A0D0 (table @ RVA 0x2A1BC):
    // Translates PerfCounter WorkUnitKind (1000..1024, 2000..2002, 3000..3002) -> WorkerDataUnitKind (1..13).
    if (raw_kind == 2000 || raw_kind == 3000) {
        out_kind = 12;
    } else if (raw_kind == 2001 || raw_kind == 2002 || raw_kind == 3001 || raw_kind == 3002) {
        out_kind = 13;
    } else if (raw_kind >= 1000 && raw_kind <= 1024) {
        static constexpr uint32_t kTranslatedKind[25] = {
            1, 4, 4, 4, 4, 2, 2, 2, 3, 3, 4, 4, 5, 5, 6, 8, 8, 10, 4, 11, 3, 9, 2, 7, 7
        };
        out_kind = kTranslatedKind[raw_kind - 1000];
    } else if (raw_kind >= 1 && raw_kind <= 11) {
        out_kind = raw_kind;
    } else {
        out_kind = 3;
    }
    out_title = win::wide_to_utf8(title_sv.data(), static_cast<int>(title_sv.size()));
    return !out_title.empty();
}

std::unordered_map<uint32_t, WorkUnitInfo> collect_work_units(HANDLE query, std::vector<uint8_t>& buf) {
    std::unordered_map<uint32_t, WorkUnitInfo> out;
    if (!query) {
        return out;
    }
    if (buf.size() < 64 * 1024) {
        buf.resize(64 * 1024);
    }
    DWORD needed = 0;
    ULONG rc = ::PerfQueryCounterData(query, reinterpret_cast<PPERF_DATA_HEADER>(buf.data()),
                                      static_cast<DWORD>(buf.size()), &needed);
    if (rc == ERROR_NOT_ENOUGH_MEMORY && needed > 0 && needed <= 16 * 1024 * 1024) {
        buf.resize((static_cast<std::size_t>(needed) + 0xFFFULL) & ~0xFFFULL);
        rc = ::PerfQueryCounterData(query, reinterpret_cast<PPERF_DATA_HEADER>(buf.data()),
                                    static_cast<DWORD>(buf.size()), &needed);
    }
    if (rc != ERROR_SUCCESS || needed < sizeof(PERF_DATA_HEADER)) {
        return out;
    }

    const auto* hdr = reinterpret_cast<const PERF_DATA_HEADER*>(buf.data());
    if (hdr->dwTotalSize < sizeof(PERF_DATA_HEADER) || hdr->dwTotalSize > buf.size()) {
        return out;
    }
    std::size_t off = sizeof(PERF_DATA_HEADER);
    for (DWORD blk = 0; blk < hdr->dwNumCounters && off + sizeof(PERF_COUNTER_HEADER) <= hdr->dwTotalSize; ++blk) {
        const auto* ch = reinterpret_cast<const PERF_COUNTER_HEADER*>(buf.data() + off);
        if (ch->dwSize < sizeof(PERF_COUNTER_HEADER) || off + ch->dwSize > hdr->dwTotalSize) {
            break;
        }
        if (ch->dwStatus == ERROR_SUCCESS &&
            (ch->dwType == PERF_COUNTERSET || ch->dwType == PERF_MULTIPLE_INSTANCES)) {
            std::size_t cur = off + sizeof(PERF_COUNTER_HEADER);
            const std::size_t blk_end = off + ch->dwSize;
            DWORD num_counters = 1;
            if (ch->dwType == PERF_COUNTERSET) {
                if (cur + sizeof(PERF_MULTI_COUNTERS) > blk_end) {
                    off += ch->dwSize;
                    continue;
                }
                const auto* mc = reinterpret_cast<const PERF_MULTI_COUNTERS*>(buf.data() + cur);
                if (mc->dwSize < sizeof(PERF_MULTI_COUNTERS) || cur + mc->dwSize > blk_end) {
                    off += ch->dwSize;
                    continue;
                }
                num_counters = mc->dwCounters;
                cur += mc->dwSize;
            }
            if (cur + sizeof(PERF_MULTI_INSTANCES) <= blk_end) {
                const auto* mi = reinterpret_cast<const PERF_MULTI_INSTANCES*>(buf.data() + cur);
                const std::size_t mi_end = std::min(blk_end, cur + static_cast<std::size_t>(mi->dwTotalSize));
                std::size_t ioff = cur + sizeof(PERF_MULTI_INSTANCES);
                for (DWORD inst_i = 0; inst_i < mi->dwInstances && ioff + sizeof(PERF_INSTANCE_HEADER) <= mi_end; ++inst_i) {
                    const auto* ih = reinterpret_cast<const PERF_INSTANCE_HEADER*>(buf.data() + ioff);
                    if (ih->Size < sizeof(PERF_INSTANCE_HEADER) || ioff + ih->Size > mi_end) {
                        break;
                    }
                    const std::size_t name_bytes = ih->Size - sizeof(PERF_INSTANCE_HEADER);
                    if (name_bytes >= sizeof(wchar_t)) {
                        const auto* wname = reinterpret_cast<const wchar_t*>(buf.data() + ioff + sizeof(PERF_INSTANCE_HEADER));
                        std::size_t wlen = name_bytes / sizeof(wchar_t);
                        while (wlen > 0 && wname[wlen - 1] == L'\0') {
                            --wlen;
                        }
                        if (wlen > 0) {
                            uint32_t pid = 0;
                            uint32_t kind = 0;
                            std::string title;
                            if (parse_work_unit_instance_name(std::wstring_view(wname, wlen), pid, kind, title)) {
                                // Exact WorkUnitDataMonitor::TopologicalSortWorkerList @ 0x140032AB8 +
                                // WorkerDataUnit::operator< @ 0x14002C330: sort by (pid, translated_kind) ascending
                                // and select the lowest translated_kind as the process's primary WorkUnit.
                                auto it = out.find(pid);
                                if (it == out.end() || kind < it->second.kind) {
                                    out[pid] = WorkUnitInfo{kind, std::move(title)};
                                }
                            }
                        }
                    }
                    ioff += ih->Size;
                    // Skip all PERF_COUNTER_DATA blocks following this instance header (one per counter in counterset).
                    bool ok_skip = true;
                    for (DWORD ci = 0; ci < num_counters; ++ci) {
                        if (ioff + sizeof(PERF_COUNTER_DATA) > mi_end) {
                            ok_skip = false;
                            break;
                        }
                        const auto* cd = reinterpret_cast<const PERF_COUNTER_DATA*>(buf.data() + ioff);
                        if (cd->dwSize < sizeof(PERF_COUNTER_DATA) || ioff + cd->dwSize > mi_end) {
                            ok_skip = false;
                            break;
                        }
                        ioff += cd->dwSize;
                    }
                    if (!ok_skip) {
                        break;
                    }
                }
            }
        }
        off += ch->dwSize;
    }
    return out;
}

ProcessPriority map_priority_class(DWORD cls) noexcept {
    switch (cls) {
        case IDLE_PRIORITY_CLASS: return ProcessPriority::Idle;
        case BELOW_NORMAL_PRIORITY_CLASS: return ProcessPriority::BelowNormal;
        case NORMAL_PRIORITY_CLASS: return ProcessPriority::Normal;
        case ABOVE_NORMAL_PRIORITY_CLASS: return ProcessPriority::AboveNormal;
        case HIGH_PRIORITY_CLASS: return ProcessPriority::High;
        case REALTIME_PRIORITY_CLASS: return ProcessPriority::Realtime;
        default: return ProcessPriority::Unknown;
    }
}

struct ProcessWindowAggregation {
    std::vector<WindowInfo> windows;
    uint64_t subgroup_mask = 0;
};

struct VisibleWindowsSnapshot {
    std::unordered_map<uint32_t, ProcessWindowAggregation> by_pid;
    std::unordered_map<std::string, ProcessWindowAggregation> detached_by_aumid;
};

std::string query_window_aumid(HWND hwnd) {
    // PKEY_AppUserModel_ID ({9F4C2855-9F79-4B39-A8D0-E1D42DE1D5F3} 5) is stored as a global atom on
    // ApplicationFrameWindow by propsys/shell32; reading it directly avoids COM initialization overhead.
    HANDLE prop = ::GetPropW(hwnd, L"{9F4C2855-9F79-4B39-A8D0-E1D42DE1D5F3} 5");
    if (!prop) {
        return {};
    }
    const uintptr_t raw = reinterpret_cast<uintptr_t>(prop);
    if (raw == 0 || raw > 0xFFFFu) {
        return {};
    }
    wchar_t atom_buf[512]{};
    const UINT n = ::GlobalGetAtomNameW(static_cast<ATOM>(raw), atom_buf, 512);
    if (n == 0) {
        return {};
    }
    return win::wide_to_utf8(atom_buf, static_cast<int>(n));
}

// Matches Taskmgr.exe WdcWindowMonitor::ShouldIncludeDesktopWindow @ 0x14001B2A8,
// EnumWindowsProc @ 0x14008D500, and DetermineProcessSubgroup @ 0x140023780.
VisibleWindowsSnapshot enumerate_visible_windows() {
    VisibleWindowsSnapshot out;
    struct DetachedCoreWindow {
        DWORD pid = 0;
        std::string title;
    };
    struct DetachedFrameWindow {
        uint64_t mask = 0;
        WindowInfo info;
    };
    struct EnumCtx {
        VisibleWindowsSnapshot* out;
        GetWindowBandFn get_window_band;
        std::vector<DetachedCoreWindow> detached_cores;
        std::vector<DetachedFrameWindow> detached_frames;
    };

    static auto get_window_band_fn = reinterpret_cast<GetWindowBandFn>(
        ::GetProcAddress(::GetModuleHandleW(L"user32.dll"), "GetWindowBand"));

    using GhostFromHungFn = HWND(WINAPI*)(HWND);
    static GhostFromHungFn ghost_from_hung = []() -> GhostFromHungFn {
        HMODULE h = ::GetModuleHandleW(L"user32.dll");
        return h ? reinterpret_cast<GhostFromHungFn>(::GetProcAddress(h, "GhostWindowFromHungWindow")) : nullptr;
    }();
    static GhostFromHungFn hung_from_ghost = []() -> GhostFromHungFn {
        HMODULE h = ::GetModuleHandleW(L"user32.dll");
        return h ? reinterpret_cast<GhostFromHungFn>(::GetProcAddress(h, "HungWindowFromGhostWindow")) : nullptr;
    }();

    EnumCtx ctx{&out, get_window_band_fn, {}, {}};

    ::EnumWindows(
        [](HWND hwnd, LPARAM lparam) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lparam);
            if (!::IsWindowVisible(hwnd)) {
                return TRUE;
            }
            // EnumWindowsProc: skip if owner exists AND owner is visible.
            HWND owner = ::GetWindow(hwnd, GW_OWNER);
            if (owner != nullptr && ::IsWindowVisible(owner)) {
                return TRUE;
            }
            // ShouldIncludeDesktopWindow: (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) must be 0.
            const LONG_PTR ex_style = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if ((ex_style & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0) {
                return TRUE;
            }
            if (ghost_from_hung) {
                HWND ghost = ghost_from_hung(hwnd);
                if (ghost != nullptr && ::IsWindowVisible(ghost)) {
                    return TRUE;
                }
            }
            if (hung_from_ghost) {
                HWND real_hung = hung_from_ghost(hwnd);
                if (real_hung != nullptr) {
                    hwnd = real_hung;
                }
            }

            wchar_t cls_buf[128]{};
            const int cls_len = ::GetClassNameW(hwnd, cls_buf, 128);
            const std::wstring_view cls(cls_buf, static_cast<size_t>(std::max(0, cls_len)));
            if (cls == L"Windows.UI.Core.CoreWindow") {
                // Minimized/suspended UWP apps detach their CoreWindow as a top-level shell-cloaked window;
                // record it as a fallback match for detached ApplicationFrameWindows without an AUMID prop.
                wchar_t core_title[256]{};
                const int core_tlen = ::GetWindowTextW(hwnd, core_title, 256);
                DWORD core_pid = 0;
                ::GetWindowThreadProcessId(hwnd, &core_pid);
                if (core_pid != 0 && core_tlen > 0) {
                    c->detached_cores.push_back({core_pid, win::wide_to_utf8(core_title, core_tlen)});
                }
                return TRUE;
            }
            if (cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd" ||
                cls == L"Shell_SecondaryTrayWnd" || cls == L"DummyDWMListenerWindow" ||
                cls == L"EdgeUiInputWndClass" ||
                cls == L"IME" || cls == L"MSCTFIME UI") {
                return TRUE;
            }

            // Exclude DWM-cloaked windows (matches WindowHandleCrawler cache filtering).
            BOOL cloaked = FALSE;
            if (SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != FALSE) {
                return TRUE;
            }

            RECT rc{};
            if (!::GetWindowRect(hwnd, &rc) || (rc.right - rc.left) <= 0 || (rc.bottom - rc.top) <= 0) {
                return TRUE;
            }

            wchar_t title_buf[256]{};
            const int title_len = ::GetWindowTextW(hwnd, title_buf, 256);
            if (title_len <= 0) {
                return TRUE;
            }

            DWORD pid = 0;
            ::GetWindowThreadProcessId(hwnd, &pid);
            if (pid == 0) {
                return TRUE;
            }

            // DetermineProcessSubgroup @ 0x140023780 via GetWindowBand
            uint64_t mask = kFlagDesktopWindow;
            DWORD band = 1; // ZBID_DESKTOP default if GetWindowBand unavailable
            if (c->get_window_band) {
                if (!c->get_window_band(hwnd, &band)) {
                    band = 1;
                }
            }
            if (band == 0x0D) {
                mask = kFlagHostedWindow;
            } else if (band == 1 || band == 2 || band == 8 || band == 0x10) {
                // ZBID_DESKTOP (1), ZBID_UIACCESS (2), ZBID_IMMERSIVE_INACTIVEMOBODY (8),
                // and ZBID_SYSTEM_TOOLS (0x10) all host real top-level app windows.
                mask = (owner == nullptr) ? kFlagWindowFrame : kFlagHostedWindow;
                if (band == 2 || band == 0x10) {
                    mask |= kFlagBandSpecial;
                }
            }

            // Unwrap ApplicationFrameWindow: attribute UWP frame window to hosted CoreWindow child PID.
            if (cls == L"ApplicationFrameWindow") {
                struct ChildSearch {
                    DWORD host_pid;
                    DWORD target_pid;
                } cs{pid, 0};
                ::EnumChildWindows(
                    hwnd,
                    [](HWND ch, LPARAM lp) -> BOOL {
                        auto* s = reinterpret_cast<ChildSearch*>(lp);
                        DWORD cpid = 0;
                        ::GetWindowThreadProcessId(ch, &cpid);
                        if (cpid != 0 && cpid != s->host_pid) {
                            s->target_pid = cpid;
                            return FALSE;
                        }
                        return TRUE;
                    },
                    reinterpret_cast<LPARAM>(&cs));
                if (cs.target_pid == 0) {
                    // Minimized/suspended UWP apps detach CoreWindow from ApplicationFrameWindow.
                    // Attribute via PKEY_AppUserModel_ID (or fallback to detached CoreWindow title match)
                    // so the app remains in "Apps" just like native Windows Task Manager.
                    WindowInfo wi;
                    wi.hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
                    wi.title = win::wide_to_utf8(title_buf, title_len);
                    wi.is_responding = (::IsHungAppWindow(hwnd) == FALSE);
                    std::string frame_aumid = query_window_aumid(hwnd);
                    if (!frame_aumid.empty()) {
                        auto& agg = c->out->detached_by_aumid[win::to_lower_ascii(frame_aumid)];
                        agg.subgroup_mask |= mask;
                        agg.windows.push_back(std::move(wi));
                    } else {
                        c->detached_frames.push_back({mask, std::move(wi)});
                    }
                    return TRUE;
                }
                pid = cs.target_pid;
            }

            WindowInfo wi;
            wi.hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
            wi.title = win::wide_to_utf8(title_buf, title_len);
            wi.is_responding = (::IsHungAppWindow(hwnd) == FALSE);

            auto& agg = c->out->by_pid[pid];
            agg.subgroup_mask |= mask;
            agg.windows.push_back(std::move(wi));
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    for (auto& df : ctx.detached_frames) {
        for (const auto& dc : ctx.detached_cores) {
            if (dc.title == df.info.title) {
                auto& agg = out.by_pid[dc.pid];
                agg.subgroup_mask |= df.mask;
                agg.windows.push_back(std::move(df.info));
                break;
            }
        }
    }

    return out;
}

std::string query_process_aumid(HANDLE hproc) {
    auto fn = get_aumid_fn();
    if (!fn || !hproc) {
        return {};
    }
    UINT32 len = 0;
    if (fn(hproc, &len, nullptr) != ERROR_INSUFFICIENT_BUFFER || len < 2 || len > 512) {
        return {};
    }
    std::wstring aumid(len, L'\0');
    if (fn(hproc, &len, aumid.data()) != ERROR_SUCCESS) {
        return {};
    }
    while (!aumid.empty() && aumid.back() == L'\0') {
        aumid.pop_back();
    }
    if (aumid.empty()) {
        return {};
    }
    return win::wide_to_utf8(aumid);
}

std::string resolve_aumid_display_name(const std::string& aumid_utf8) {
    if (aumid_utf8.empty()) {
        return {};
    }
    const std::wstring aumid = win::utf8_to_wide(aumid_utf8);
    if (aumid.empty()) {
        return {};
    }

    static std::mutex s_mu;
    static std::unordered_map<std::wstring, std::string> s_cache;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (auto it = s_cache.find(aumid); it != s_cache.end()) {
            return it->second;
        }
    }

    std::string out;
    const HRESULT hr_co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool need_uninit = SUCCEEDED(hr_co);

    IShellItem2* psi2 = nullptr;
    if (SUCCEEDED(::SHCreateItemInKnownFolder(FOLDERID_AppsFolder, 0, aumid.c_str(), IID_PPV_ARGS(&psi2))) && psi2) {
        IPropertyStore* pstore = nullptr;
        if (SUCCEEDED(psi2->GetPropertyStore(GPS_DEFAULT, IID_PPV_ARGS(&pstore))) && pstore) {
            static const PROPERTYKEY kPkeyTileLongDisplayName = {
                {0x86D40B4D, 0x9069, 0x443C, {0xB3, 0x9A, 0x2A, 0x53, 0xB4, 0x0D, 0xC4, 0x75}}, 11
            };
            static const PROPERTYKEY kPkeyItemNameDisplay = {
                {0xB725F130, 0x47EF, 0x101A, {0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0xEB, 0xAC}}, 10
            };
            auto read_pkey = [&](const PROPERTYKEY& pk) -> std::string {
                PROPVARIANT pv;
                ::PropVariantInit(&pv);
                std::string res;
                if (SUCCEEDED(pstore->GetValue(pk, &pv))) {
                    if (pv.vt == VT_LPWSTR && pv.pwszVal && pv.pwszVal[0] != L'\0') {
                        res = win::wide_to_utf8(pv.pwszVal);
                    } else if (pv.vt == VT_BSTR && pv.bstrVal && pv.bstrVal[0] != L'\0') {
                        res = win::wide_to_utf8(pv.bstrVal);
                    }
                }
                ::PropVariantClear(&pv);
                return res;
            };
            out = read_pkey(kPkeyTileLongDisplayName);
            if (out.empty()) {
                out = read_pkey(kPkeyItemNameDisplay);
            }
            pstore->Release();
        }
        psi2->Release();
    }
    if (need_uninit) {
        ::CoUninitialize();
    }

    {
        std::lock_guard<std::mutex> lock(s_mu);
        s_cache.emplace(aumid, out);
    }
    return out;
}

std::string resolve_uwp_display_name(const std::string& package_full_name) {
    if (package_full_name.empty()) return {};
    static std::mutex s_mu;
    static std::unordered_map<std::string, std::string> cache;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (auto it = cache.find(package_full_name); it != cache.end()) {
            return it->second;
        }
    }
    std::string out;
    std::wstring key_path =
        L"Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages\\" +
        win::utf8_to_wide(package_full_name);
    win::UniqueRegKey pkg_key;
    if (::RegOpenKeyExW(HKEY_CLASSES_ROOT, key_path.c_str(), 0, KEY_READ, pkg_key.put()) == ERROR_SUCCESS) {
        wchar_t val[512]{};
        DWORD val_bytes = sizeof(val);
        DWORD type = 0;
        if (::RegQueryValueExW(pkg_key.get(), L"DisplayName", nullptr, &type,
                               reinterpret_cast<LPBYTE>(val), &val_bytes) == ERROR_SUCCESS &&
            type == REG_SZ && val[0] != L'\0') {
            if (val[0] == L'@') {
                wchar_t resolved[512]{};
                if (SUCCEEDED(::SHLoadIndirectString(val, resolved, static_cast<UINT>(_countof(resolved)), nullptr)) &&
                    resolved[0] != L'\0') {
                    out = win::wide_to_utf8(resolved);
                }
            } else {
                std::string raw = win::wide_to_utf8(val);
                if (raw.rfind("ms-resource:", 0) != 0) {
                    out = std::move(raw);
                }
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(s_mu);
        cache.emplace(package_full_name, out);
    }
    return out;
}

bool is_64bit_windows() noexcept {
    static const bool x64 = []() {
        SYSTEM_INFO si{};
        ::GetNativeSystemInfo(&si);
        return si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ||
               si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64;
    }();
    return x64;
}

std::string query_command_line(HANDLE hproc) {
    auto fn = get_nt_query_proc_info();
    if (!fn) {
        return {};
    }
    constexpr ULONG kProcessCommandLineInformation = 60;
    ULONG needed = 0;
    NTSTATUS st = fn(hproc, kProcessCommandLineInformation, nullptr, 0, &needed);
    if (st != kStatusInfoLengthMismatch && needed == 0) {
        return {};
    }
    if (needed == 0 || needed > 1024 * 1024) {
        return {};
    }
    std::vector<uint8_t> buf(needed);
    st = fn(hproc, kProcessCommandLineInformation, buf.data(), needed, &needed);
    if (st < 0) {
        return {};
    }
    const auto* us = reinterpret_cast<const UNICODE_STRING*>(buf.data());
    if (!us->Buffer || us->Length == 0) {
        return {};
    }
    return win::wide_to_utf8(us->Buffer, static_cast<int>(us->Length / sizeof(wchar_t)));
}

IntegrityLevel map_integrity_rid(DWORD rid) noexcept {
    if (rid >= SECURITY_MANDATORY_SYSTEM_RID) return IntegrityLevel::System;
    if (rid >= SECURITY_MANDATORY_HIGH_RID) return IntegrityLevel::High;
    if (rid >= SECURITY_MANDATORY_MEDIUM_RID) return IntegrityLevel::Medium;
    if (rid >= SECURITY_MANDATORY_LOW_RID) return IntegrityLevel::Low;
    return IntegrityLevel::Untrusted;
}

void query_token_info(
    HANDLE hproc,
    std::string& user_name,
    bool& is_elevated,
    bool& is_uac_virt,
    IntegrityLevel& integrity) {
    HANDLE raw_token = nullptr;
    if (!::OpenProcessToken(hproc, TOKEN_QUERY, &raw_token)) {
        return;
    }
    win::UniqueHandle token(raw_token);

    DWORD len = 0;
    ::GetTokenInformation(token.get(), TokenUser, nullptr, 0, &len);
    if (len > 0) {
        std::vector<uint8_t> buf(len);
        if (::GetTokenInformation(token.get(), TokenUser, buf.data(), len, &len)) {
            const auto* tu = reinterpret_cast<const TOKEN_USER*>(buf.data());
            wchar_t name_buf[256]{};
            wchar_t dom_buf[256]{};
            DWORD name_len = 256;
            DWORD dom_len = 256;
            SID_NAME_USE use = SidTypeUnknown;
            if (::LookupAccountSidW(nullptr, tu->User.Sid, name_buf, &name_len, dom_buf, &dom_len, &use)) {
                std::string dom = win::wide_to_utf8(dom_buf);
                std::string usr = win::wide_to_utf8(name_buf);
                user_name = !dom.empty() ? (dom + "\\" + usr) : usr;
            }
        }
    }

    TOKEN_ELEVATION elev{};
    DWORD ret = 0;
    if (::GetTokenInformation(token.get(), TokenElevation, &elev, sizeof(elev), &ret)) {
        is_elevated = (elev.TokenIsElevated != 0);
    }

    DWORD virt = 0;
    if (::GetTokenInformation(token.get(), TokenVirtualizationEnabled, &virt, sizeof(virt), &ret)) {
        is_uac_virt = (virt != 0);
    }

    DWORD il_len = 0;
    ::GetTokenInformation(token.get(), TokenIntegrityLevel, nullptr, 0, &il_len);
    if (il_len > 0) {
        std::vector<uint8_t> il_buf(il_len);
        if (::GetTokenInformation(token.get(), TokenIntegrityLevel, il_buf.data(), il_len, &il_len)) {
            const auto* tml = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(il_buf.data());
            if (tml->Label.Sid) {
                UCHAR count = *::GetSidSubAuthorityCount(tml->Label.Sid);
                if (count > 0) {
                    DWORD rid = *::GetSidSubAuthority(tml->Label.Sid, count - 1);
                    integrity = map_integrity_rid(rid);
                }
            }
        }
    }
}

// Exact TaskManagerDataLayer.dll ShellAPIs::GetShortcutDisplayName @ 0x180073D10:
// Uses CLSID_StartMenuCacheAndAppResolver + IApplicationResolver -> SHGetIDListFromObject
// -> SHGetFileInfoW(SHGFI_PIDL | SHGFI_DISPLAYNAME) to obtain the localized shortcut display name.
struct IApplicationResolverWin11 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Reserved0() = 0; // +0x18
    virtual HRESULT STDMETHODCALLTYPE Reserved1() = 0; // +0x20
    virtual HRESULT STDMETHODCALLTYPE Reserved2() = 0; // +0x28
    virtual HRESULT STDMETHODCALLTYPE Reserved3() = 0; // +0x30
    virtual HRESULT STDMETHODCALLTYPE GetShortcutForProcess(DWORD dwProcessID, IShellItem** ppsi) = 0; // +0x38
    virtual HRESULT STDMETHODCALLTYPE Reserved5() = 0; // +0x40
    virtual HRESULT STDMETHODCALLTYPE GetBestShortcutAndAppIDForAppPath(
        LPCWSTR pszAppPath, IShellItem** ppsi, LPWSTR* ppszAppID) = 0; // +0x48
};

std::string resolve_start_menu_app_name(uint32_t pid, const std::string& image_path) {
    if (image_path.empty()) {
        return {};
    }
    const std::string key = win::to_lower_ascii(image_path);
    // Explorer.exe uses Taskmgr's dedicated IsExplorerPath naming path ("File Explorer"),
    // never a Start Menu shortcut target (which can point to SDK/folder shortcuts).
    if (key.size() >= 13 && key.compare(key.size() - 13, 13, "\\explorer.exe") == 0) {
        return {};
    }

    static std::mutex s_mu;
    static std::unordered_map<std::string, std::string> s_cache;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        auto it = s_cache.find(key);
        if (it != s_cache.end()) {
            return it->second;
        }
    }

    std::string result;
    const HRESULT hr_co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool need_uninit = SUCCEEDED(hr_co);

    static constexpr CLSID kClsidAppResolver = {
        0x660b90c8, 0x73a9, 0x4b58, {0x8c, 0xae, 0x35, 0x5b, 0x7f, 0x55, 0x34, 0x1b}
    };
    static constexpr IID kIidAppResolver = {
        0xde25675a, 0x72de, 0x44b4, {0x93, 0x73, 0x05, 0x17, 0x04, 0x50, 0xc1, 0x40}
    };

    IApplicationResolverWin11* resolver = nullptr;
    if (SUCCEEDED(::CoCreateInstance(kClsidAppResolver, nullptr, CLSCTX_INPROC_SERVER,
                                     kIidAppResolver, reinterpret_cast<void**>(&resolver))) &&
        resolver) {
        IShellItem* psi = nullptr;
        HRESULT hr = E_FAIL;
        // Exact ShellAPIs::GetShortcutDisplayName @ 0x180073D10 order:
        // 1) Try GetShortcutForProcess(pid) first;
        // 2) Fall back to GetBestShortcutAndAppIDForAppPath(image_path).
        if (pid > 4) {
            hr = resolver->GetShortcutForProcess(pid, &psi);
        }
        if (FAILED(hr) || !psi) {
            const std::wstring wpath = win::utf8_to_wide(image_path);
            LPWSTR app_id = nullptr;
            hr = resolver->GetBestShortcutAndAppIDForAppPath(wpath.c_str(), &psi, &app_id);
            if (app_id) {
                ::CoTaskMemFree(app_id);
            }
        }
        if (SUCCEEDED(hr) && psi) {
            PIDLIST_ABSOLUTE pidl = nullptr;
            if (SUCCEEDED(::SHGetIDListFromObject(psi, &pidl)) && pidl) {
                SHFILEINFOW sfi{};
                if (::SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pidl), 0, &sfi, sizeof(sfi),
                                     SHGFI_PIDL | SHGFI_DISPLAYNAME) &&
                    sfi.szDisplayName[0] != L'\0') {
                    std::string disp = win::wide_to_utf8(sfi.szDisplayName);
                    const std::string disp_low = win::to_lower_ascii(disp);
                    if (!disp.empty() &&
                        disp_low.find("uninstall") == std::string::npos &&
                        disp.find("卸载") == std::string::npos) {
                        result = std::move(disp);
                    }
                }
                ::CoTaskMemFree(pidl);
            }
            psi->Release();
        }
        resolver->Release();
    }
    if (need_uninit) {
        ::CoUninitialize();
    }

    {
        std::lock_guard<std::mutex> lock(s_mu);
        s_cache.emplace(key, result);
    }
    return result;
}

const std::string& get_windows_dir_lower() {
    static const std::string dir = []() {
        wchar_t buf[MAX_PATH]{};
        const UINT n = ::GetWindowsDirectoryW(buf, MAX_PATH);
        std::string s = (n > 0 && n < MAX_PATH) ? win::to_lower_ascii(win::wide_to_utf8(buf, static_cast<int>(n)))
                                                : std::string("c:\\windows");
        if (!s.empty() && s.back() != '\\') {
            s.push_back('\\');
        }
        return s;
    }();
    return dir;
}

bool is_under_windows_dir_non_driverstore(const std::string& lower_path) noexcept {
    if (lower_path.empty()) {
        return false;
    }
    const std::string& win_dir = get_windows_dir_lower();
    if (lower_path.rfind(win_dir, 0) != 0) {
        return false;
    }
    if (lower_path.find("\\driverstore\\") != std::string::npos) {
        return false;
    }
    return true;
}

struct ScmServicePids {
    std::unordered_set<uint32_t> share_service_pids;
    std::unordered_set<uint32_t> all_service_pids;
};

ScmServicePids query_active_scm_pids() {
    ScmServicePids out;
    win::UniqueServiceHandle scm(::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE));
    if (!scm) {
        return out;
    }
    DWORD bytes_needed = 0;
    DWORD services_returned = 0;
    DWORD resume_handle = 0;
    ::EnumServicesStatusExW(
        scm.get(), SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE,
        nullptr, 0, &bytes_needed, &services_returned, &resume_handle, nullptr);
    if (bytes_needed == 0 || bytes_needed > 4 * 1024 * 1024) {
        return out;
    }
    std::vector<uint8_t> buf(bytes_needed);
    if (::EnumServicesStatusExW(
            scm.get(), SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE,
            buf.data(), bytes_needed, &bytes_needed, &services_returned, &resume_handle, nullptr)) {
        const auto* entries = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
        out.all_service_pids.reserve(services_returned);
        out.share_service_pids.reserve(services_returned);
        for (DWORD i = 0; i < services_returned; ++i) {
            const auto& st = entries[i].ServiceStatusProcess;
            if (st.dwProcessId > 4) {
                out.all_service_pids.insert(st.dwProcessId);
                if ((st.dwServiceType & SERVICE_WIN32_SHARE_PROCESS) != 0) {
                    out.share_service_pids.insert(st.dwProcessId);
                }
            }
        }
    }
    return out;
}

std::string expand_env_path_lower(const wchar_t* pattern) {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = ::ExpandEnvironmentStringsW(pattern, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return {};
    }
    return win::to_lower_ascii(win::wide_to_utf8(buf, static_cast<int>(n - 1)));
}

// Exact 14-entry TmSpecialProcesses::CriticalProcessPaths @ 0x140577740
bool is_critical_process_path(const std::string& image_path) {
    if (image_path.empty()) {
        return false;
    }
    static const std::unordered_set<std::string> kPaths = []() {
        const wchar_t* raw[] = {
            L"%windir%\\system32\\winlogon.exe",
            L"%windir%\\system32\\wininit.exe",
            L"%windir%\\system32\\csrss.exe",
            L"%windir%\\system32\\lsass.exe",
            L"%windir%\\system32\\smss.exe",
            L"%windir%\\system32\\services.exe",
            L"%windir%\\system32\\taskeng.exe",
            L"%windir%\\system32\\taskhost.exe",
            L"%windir%\\system32\\dwm.exe",
            L"%windir%\\system32\\conhost.exe",
            L"%windir%\\system32\\svchost.exe",
            L"%windir%\\system32\\sihost.exe",
            L"%programfiles%\\Windows Defender\\msmpeng.exe",
            L"%programfiles%\\Windows Defender\\nissrv.exe",
        };
        std::unordered_set<std::string> out;
        out.reserve(32);
        for (const wchar_t* p : raw) {
            std::string exp = expand_env_path_lower(p);
            if (!exp.empty()) out.insert(std::move(exp));
        }
        return out;
    }();
    return kPaths.count(win::to_lower_ascii(image_path)) > 0;
}

// Fallback for PPL / access-denied processes where QueryFullProcessImageNameW fails:
// matches the exact 14 executable names from TmSpecialProcesses::CriticalProcessPaths.
bool is_critical_process_name_fallback(const std::string& image_name) {
    if (image_name.empty()) {
        return false;
    }
    static const std::unordered_set<std::string> kNames = {
        "winlogon.exe",
        "wininit.exe",
        "csrss.exe",
        "lsass.exe",
        "smss.exe",
        "services.exe",
        "taskeng.exe",
        "taskhost.exe",
        "dwm.exe",
        "conhost.exe",
        "svchost.exe",
        "sihost.exe",
        "msmpeng.exe",
        "nissrv.exe",
    };
    return kNames.count(win::to_lower_ascii(image_name)) > 0;
}

std::string extract_package_family_name(const std::string& package_full_name) {
    if (package_full_name.empty()) {
        return {};
    }
    // PackageFullName: <Name>_<Version>_<Arch>_<ResourceId>_<PublisherId>
    // PackageFamilyName: <Name>_<PublisherId>
    const std::size_t first_us = package_full_name.find('_');
    const std::size_t last_us = package_full_name.rfind('_');
    if (first_us != std::string::npos && last_us != std::string::npos && last_us > first_us) {
        return win::to_lower_ascii(package_full_name.substr(0, first_us) + package_full_name.substr(last_us));
    }
    return win::to_lower_ascii(package_full_name);
}

// Counts visible apps (VisualElements without AppListEntry="none") in an AppxManifest.xml.
// Returns >= 0 when an <Applications> section is parsed, or -1 if the manifest cannot be parsed.
int count_visible_apps_in_appx_manifest(const std::string& raw_xml) {
    if (raw_xml.empty()) {
        return -1;
    }

    // Handle UTF-16LE BOM if present (rare; AppxManifest.xml is almost always UTF-8).
    std::string xml;
    if (raw_xml.size() >= 2 &&
        static_cast<unsigned char>(raw_xml[0]) == 0xFF &&
        static_cast<unsigned char>(raw_xml[1]) == 0xFE) {
        const std::size_t wlen = (raw_xml.size() - 2) / 2;
        std::wstring wxml(wlen, L'\0');
        std::memcpy(wxml.data(), raw_xml.data() + 2, wlen * 2);
        xml = win::wide_to_utf8(wxml);
    } else {
        xml = raw_xml;
    }

    // Strip XML comments <!-- ... --> so commented-out entries are ignored.
    std::string clean;
    clean.reserve(xml.size());
    for (std::size_t pos = 0; pos < xml.size();) {
        const std::size_t cstart = xml.find("<!--", pos);
        if (cstart == std::string::npos) {
            clean.append(xml, pos, std::string::npos);
            break;
        }
        clean.append(xml, pos, cstart - pos);
        const std::size_t cend = xml.find("-->", cstart + 4);
        if (cend == std::string::npos) {
            break;
        }
        pos = cend + 3;
    }

    const std::string low = win::to_lower_ascii(clean);
    auto is_xml_space = [](char ch) noexcept -> bool {
        return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
    };

    const std::size_t apps_open = low.find("<applications");
    if (apps_open == std::string::npos) {
        return -1;
    }
    const std::size_t apps_close = low.find("</applications>", apps_open);
    const std::size_t scan_end = (apps_close != std::string::npos) ? apps_close : low.size();

    int visible = 0;
    std::size_t pos = apps_open + 13;
    while (pos < scan_end) {
        const std::size_t app_start = low.find("<application", pos);
        if (app_start == std::string::npos || app_start >= scan_end) {
            break;
        }
        const std::size_t after_name = app_start + 12;
        if (after_name >= scan_end ||
            (!is_xml_space(low[after_name]) && low[after_name] != '>' && low[after_name] != '/')) {
            pos = after_name;
            continue;
        }
        const std::size_t open_end = low.find('>', after_name);
        if (open_end == std::string::npos || open_end >= scan_end) {
            break;
        }
        // Self-closing <Application .../> has no VisualElements child.
        if (open_end > after_name && low[open_end - 1] == '/') {
            pos = open_end + 1;
            continue;
        }
        const std::size_t app_close = low.find("</application>", open_end + 1);
        const std::size_t elem_end = (app_close != std::string::npos && app_close < scan_end) ? app_close : scan_end;

        // Locate <VisualElements ...> or <prefix:VisualElements ...> inside this <Application>.
        std::size_t ve_pos = open_end + 1;
        while (ve_pos < elem_end) {
            const std::size_t ve = low.find("visualelements", ve_pos);
            if (ve == std::string::npos || ve >= elem_end) {
                break;
            }
            const std::size_t ve_after = ve + 14;
            const bool valid_prefix = (ve > open_end && (low[ve - 1] == '<' || low[ve - 1] == ':'));
            const bool valid_suffix = (ve_after < elem_end &&
                (is_xml_space(low[ve_after]) || low[ve_after] == '>' || low[ve_after] == '/'));
            if (!valid_prefix || !valid_suffix) {
                ve_pos = ve_after;
                continue;
            }
            const std::size_t ve_tag_end = low.find('>', ve_after);
            if (ve_tag_end == std::string::npos || ve_tag_end >= elem_end) {
                break;
            }

            // Check AppListEntry attribute (default is visible unless explicitly "none").
            bool is_none = false;
            std::size_t attr_search = ve_after;
            while (attr_search < ve_tag_end) {
                const std::size_t a = low.find("applistentry", attr_search);
                if (a == std::string::npos || a >= ve_tag_end) {
                    break;
                }
                if (a > ve_after && !is_xml_space(low[a - 1])) {
                    attr_search = a + 12;
                    continue;
                }
                std::size_t p = a + 12;
                while (p < ve_tag_end && is_xml_space(low[p])) ++p;
                if (p < ve_tag_end && low[p] == '=') {
                    ++p;
                    while (p < ve_tag_end && is_xml_space(low[p])) ++p;
                    if (p < ve_tag_end && (low[p] == '"' || low[p] == '\'')) {
                        const char quote = low[p++];
                        const std::size_t qend = low.find(quote, p);
                        if (qend != std::string::npos && qend < ve_tag_end) {
                            std::size_t vstart = p;
                            std::size_t vend = qend;
                            while (vstart < vend && is_xml_space(low[vstart])) ++vstart;
                            while (vend > vstart && is_xml_space(low[vend - 1])) --vend;
                            if (low.compare(vstart, vend - vstart, "none") == 0) {
                                is_none = true;
                            }
                        }
                    }
                }
                break;
            }
            if (!is_none) {
                ++visible;
            }
            break;
        }

        pos = (app_close != std::string::npos && app_close < scan_end) ? (app_close + 14) : scan_end;
    }

    return visible;
}

// Counts visible apps (AppListEntry != "none") in a packaged app using public, version-independent
// GetPackagePathByFullName + AppxManifest.xml (avoiding undocumented internal WinRT vtables whose
// layout differs across Windows 11 23H2 / 24H2 builds).
// Returns >= 0 on success, or -1 if the package manifest is unavailable (e.g. unit tests).
int query_package_visible_app_count(const std::string& package_full_name) {
    if (package_full_name.empty()) {
        return -1;
    }
    const std::string key = win::to_lower_ascii(package_full_name);
    static std::mutex s_mu;
    static std::unordered_map<std::string, int> s_cache;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (auto it = s_cache.find(key); it != s_cache.end()) {
            return it->second;
        }
    }

    using GetPkgPathFn = LONG(WINAPI*)(PCWSTR, UINT32*, PWSTR);
    static const GetPkgPathFn get_pkg_path = []() -> GetPkgPathFn {
        HMODULE h = ::GetModuleHandleW(L"kernel32.dll");
        return h ? reinterpret_cast<GetPkgPathFn>(::GetProcAddress(h, "GetPackagePathByFullName")) : nullptr;
    }();

    int visible_count = -1;
    if (get_pkg_path) {
        const std::wstring wpkg = win::utf8_to_wide(package_full_name);
        UINT32 path_len = 0;
        if (get_pkg_path(wpkg.c_str(), &path_len, nullptr) == ERROR_INSUFFICIENT_BUFFER &&
            path_len >= 2 && path_len <= 4096) {
            std::wstring pkg_dir(path_len, L'\0');
            if (get_pkg_path(wpkg.c_str(), &path_len, pkg_dir.data()) == ERROR_SUCCESS) {
                while (!pkg_dir.empty() && pkg_dir.back() == L'\0') {
                    pkg_dir.pop_back();
                }
                if (!pkg_dir.empty()) {
                    const std::wstring manifest_path = pkg_dir + L"\\AppxManifest.xml";
                    HANDLE hf = ::CreateFileW(manifest_path.c_str(), GENERIC_READ,
                                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (hf != INVALID_HANDLE_VALUE) {
                        LARGE_INTEGER sz{};
                        std::string xml;
                        if (::GetFileSizeEx(hf, &sz) && sz.QuadPart > 0 && sz.QuadPart < 2 * 1024 * 1024) {
                            xml.resize(static_cast<std::size_t>(sz.QuadPart));
                            DWORD rd = 0;
                            if (::ReadFile(hf, xml.data(), static_cast<DWORD>(xml.size()), &rd, nullptr)) {
                                xml.resize(rd);
                            } else {
                                xml.clear();
                            }
                        }
                        ::CloseHandle(hf);
                        if (!xml.empty()) {
                            visible_count = count_visible_apps_in_appx_manifest(xml);
                        }
                    }
                }
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(s_mu);
        s_cache.emplace(key, visible_count);
    }
    return visible_count;
}

bool is_runtime_broker_process(const ProcessInfo& p) noexcept {
    const std::string low_name = win::to_lower_ascii(p.name);
    if (low_name == "runtimebroker.exe") {
        return true;
    }
    if (!p.aumid.empty()) {
        const std::string low_aumid = win::to_lower_ascii(p.aumid);
        const std::size_t bang = low_aumid.rfind('!');
        if (bang != std::string::npos && low_aumid.compare(bang + 1, 13, "runtimebroker") == 0) {
            return true;
        }
    }
    return false;
}

// +0x4BD: BackgroundTaskHost.exe / BackgroundTransferHost.exe
bool is_background_broker_path(const std::string& image_path, const std::string& image_name = {}) {
    if (!image_path.empty()) {
        static const std::unordered_set<std::string> kPaths = []() {
            const wchar_t* raw[] = {
                L"%windir%\\system32\\backgroundTaskHost.exe",
                L"%windir%\\system32\\backgroundTransferHost.exe",
                L"%windir%\\syswow64\\backgroundTaskHost.exe",
                L"%windir%\\syswow64\\backgroundTransferHost.exe",
            };
            std::unordered_set<std::string> out;
            for (const wchar_t* p : raw) {
                std::string exp = expand_env_path_lower(p);
                if (!exp.empty()) out.insert(std::move(exp));
            }
            return out;
        }();
        if (kPaths.count(win::to_lower_ascii(image_path)) > 0) {
            return true;
        }
    }
    if (!image_name.empty()) {
        const std::string low = win::to_lower_ascii(image_name);
        return low == "backgroundtaskhost.exe" || low == "backgroundtransferhost.exe";
    }
    return false;
}

// Bit 26 (0x4000000): TmSpecialProcesses::IsPickerHostPath
bool is_picker_host_path(const std::string& image_path) {
    if (image_path.empty()) {
        return false;
    }
    static const std::unordered_set<std::string> kPaths = []() {
        const wchar_t* raw[] = {
            L"%windir%\\system32\\PickerHost.exe",
            L"%windir%\\syswow64\\PickerHost.exe",
        };
        std::unordered_set<std::string> out;
        for (const wchar_t* p : raw) {
            std::string exp = expand_env_path_lower(p);
            if (!exp.empty()) out.insert(std::move(exp));
        }
        return out;
    }();
    return kPaths.count(win::to_lower_ascii(image_path)) > 0;
}

// Bit 16 (0x10000): TmSpecialProcesses::IsSidebarPath
bool is_sidebar_path(const std::string& image_path) {
    if (image_path.empty()) {
        return false;
    }
    static const std::unordered_set<std::string> kPaths = []() {
        const wchar_t* raw[] = {
            L"%programfiles%\\Windows Sidebar\\sidebar.exe",
            L"%programfiles(x86)%\\Windows Sidebar\\sidebar.exe",
        };
        std::unordered_set<std::string> out;
        for (const wchar_t* p : raw) {
            std::string exp = expand_env_path_lower(p);
            if (!exp.empty()) out.insert(std::move(exp));
        }
        return out;
    }();
    return kPaths.count(win::to_lower_ascii(image_path)) > 0;
}

// Bit 23 (0x800000): TmSpecialProcesses::IsTMPath
bool is_tm_path(const std::string& image_path) {
    if (image_path.empty()) {
        return false;
    }
    static const std::unordered_set<std::string> kPaths = []() {
        const wchar_t* raw[] = {
            L"%windir%\\system32\\Taskmgr.exe",
            L"%windir%\\syswow64\\Taskmgr.exe",
        };
        std::unordered_set<std::string> out;
        for (const wchar_t* p : raw) {
            std::string exp = expand_env_path_lower(p);
            if (!exp.empty()) out.insert(std::move(exp));
        }
        return out;
    }();
    return kPaths.count(win::to_lower_ascii(image_path)) > 0;
}

bool is_non_aggregatable_path(const std::string& image_path) {
    if (image_path.empty()) {
        return false;
    }
    static const std::unordered_set<std::string> kPaths = []() {
        const wchar_t* raw[] = {
            L"%windir%\\explorer.exe",
            L"%windir%\\system32\\WerFault.exe",
        };
        std::unordered_set<std::string> out;
        for (const wchar_t* p : raw) {
            std::string exp = expand_env_path_lower(p);
            if (!exp.empty()) out.insert(std::move(exp));
        }
        return out;
    }();
    return kPaths.count(win::to_lower_ascii(image_path)) > 0;
}

// Bit 4 (0x10): TmSpecialProcesses::IsExplorerPath
bool is_explorer_path(const std::string& image_path) {
    if (image_path.empty()) {
        return false;
    }
    static const std::string kExplorer = expand_env_path_lower(L"%windir%\\explorer.exe");
    return !kExplorer.empty() && win::to_lower_ascii(image_path) == kExplorer;
}

// Matches Taskmgr.exe WdcApplicationsMonitor::IsCriticalProcess @ 0x1400912F4:
// NtQueryInformationProcess(ProcessBreakOnTermination /*29*/).
bool query_process_break_on_termination(HANDLE hproc, uint32_t pid) noexcept {
    auto fn = get_nt_query_proc_info();
    if (!fn || pid <= 4) {
        return false;
    }
    constexpr ULONG kProcessBreakOnTermination = 29;
    ULONG break_val = 0;
    ULONG ret_len = 0;
    if (hproc) {
        const NTSTATUS st = fn(hproc, kProcessBreakOnTermination, &break_val, sizeof(break_val), &ret_len);
        if (st >= 0) {
            return break_val != 0;
        }
    }
    // Fallback with PROCESS_QUERY_INFORMATION if limited handle was denied.
    win::UniqueHandle hfull(::OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid));
    if (!hfull) {
        return false;
    }
    const NTSTATUS st = fn(hfull.get(), kProcessBreakOnTermination, &break_val, sizeof(break_val), &ret_len);
    return (st >= 0) && (break_val != 0);
}

std::string resolve_window_relaunch_display_name(uint64_t hwnd_val, uint64_t proc_create_time) {
    HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(hwnd_val));
    if (!hwnd || !::IsWindow(hwnd)) {
        return {};
    }

    static std::mutex s_mu;
    static std::unordered_map<uint64_t, std::pair<uint64_t, std::string>> s_cache;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (auto it = s_cache.find(hwnd_val); it != s_cache.end() && it->second.first == proc_create_time) {
            return it->second.second;
        }
    }

    // SHGetPropertyStoreForWindow -> propsys -> combase dereferences thread COM TLS;
    // ensure COM is initialized on the calling worker thread before invoking it.
    const HRESULT hr_co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr_co) && hr_co != RPC_E_CHANGED_MODE) {
        return {};
    }
    struct CoGuard {
        bool need_uninit = false;
        ~CoGuard() {
            if (need_uninit) {
                ::CoUninitialize();
            }
        }
    } co_guard{SUCCEEDED(hr_co)};

    IPropertyStore* pstore = nullptr;
    if (FAILED(::SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&pstore))) || !pstore) {
        std::lock_guard<std::mutex> lock(s_mu);
        if (s_cache.size() > 256) s_cache.clear();
        s_cache[hwnd_val] = {proc_create_time, {}};
        return {};
    }
    static const PROPERTYKEY kPkeyRelaunchDisplayName = {
        {0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 4
    };
    PROPVARIANT pv;
    ::PropVariantInit(&pv);
    std::string out;
    if (SUCCEEDED(pstore->GetValue(kPkeyRelaunchDisplayName, &pv))) {
        const wchar_t* raw = nullptr;
        if (pv.vt == VT_LPWSTR && pv.pwszVal && pv.pwszVal[0] != L'\0') {
            raw = pv.pwszVal;
        } else if (pv.vt == VT_BSTR && pv.bstrVal && pv.bstrVal[0] != L'\0') {
            raw = pv.bstrVal;
        }
        if (raw) {
            if (raw[0] == L'@') {
                wchar_t resolved[512]{};
                if (SUCCEEDED(::SHLoadIndirectString(raw, resolved, static_cast<UINT>(_countof(resolved)), nullptr)) &&
                    resolved[0] != L'\0') {
                    out = win::wide_to_utf8(resolved);
                }
            } else {
                out = win::wide_to_utf8(raw);
            }
        }
    }
    ::PropVariantClear(&pv);
    pstore->Release();

    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (s_cache.size() > 256) s_cache.clear();
        s_cache[hwnd_val] = {proc_create_time, out};
    }
    return out;
}

const std::string& get_ntoskrnl_file_description() {
    static const std::string desc = []() {
        wchar_t buf[MAX_PATH]{};
        const DWORD n = ::ExpandEnvironmentStringsW(L"%SystemRoot%\\System32\\ntoskrnl.exe", buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            auto ver = win::query_file_version_strings(std::wstring(buf, n - 1));
            if (!ver.file_description.empty()) {
                return ver.file_description;
            }
        }
        return std::string("NT Kernel & System");
    }();
    return desc;
}

bool is_kernel_virtual_process_name(const std::string& name) noexcept {
    if (name.empty()) {
        return false;
    }
    const std::string low = win::to_lower_ascii(name);
    return low.size() < 4 || low.compare(low.size() - 4, 4, ".exe") != 0;
}

} // namespace

ProcessCollector::ProcessCollector() {
    SYSTEM_INFO si{};
    ::GetNativeSystemInfo(&si);
    logical_processors_ = (si.dwNumberOfProcessors > 0) ? si.dwNumberOfProcessors : 1;
    own_pid_ = ::GetCurrentProcessId();
    DWORD sess = 0;
    if (::ProcessIdToSessionId(own_pid_, &sess)) {
        own_session_id_ = sess;
    }
    sys_info_buf_.resize(512 * 1024);
    work_unit_query_ = open_work_unit_query();
}

ProcessCollector::~ProcessCollector() {
    HANDLE q = static_cast<HANDLE>(work_unit_query_);
    close_work_unit_query(q);
    work_unit_query_ = nullptr;
}

double ProcessCollector::compute_cpu_percent(
    uint64_t delta_proc_100ns,
    uint64_t delta_wall_100ns,
    uint32_t logical_processors) noexcept {
    if (delta_wall_100ns == 0 || logical_processors == 0) {
        return 0.0;
    }
    double pct = (static_cast<double>(delta_proc_100ns) /
                  (static_cast<double>(delta_wall_100ns) * static_cast<double>(logical_processors))) * 100.0;
    if (pct < 0.0) return 0.0;
    if (pct > 100.0) return 100.0;
    return pct;
}

double ProcessCollector::compute_cycle_cpu_percent(
    uint64_t delta_proc_cycles,
    uint64_t total_system_cycles) noexcept {
    if (total_system_cycles == 0 || delta_proc_cycles == 0) {
        return 0.0;
    }
    double pct = (static_cast<double>(delta_proc_cycles) / static_cast<double>(total_system_cycles)) * 100.0;
    if (pct < 0.0) return 0.0;
    if (pct > 100.0) return 100.0;
    return pct;
}

PowerUsageLevel ProcessCollector::estimate_power_usage(
    double cpu_percent,
    double gpu_percent,
    double disk_bytes_per_sec) noexcept {
    const double score = estimate_power_score(cpu_percent, gpu_percent, disk_bytes_per_sec);
    if (score >= 25.0) return PowerUsageLevel::VeryHigh;
    if (score >= 12.0) return PowerUsageLevel::High;
    if (score >= 4.0)  return PowerUsageLevel::Moderate;
    if (score >= 0.8)  return PowerUsageLevel::Low;
    return PowerUsageLevel::VeryLow;
}

double ProcessCollector::estimate_power_score(
    double cpu_percent,
    double gpu_percent,
    double disk_bytes_per_sec) noexcept {
    const double disk_mb_s = disk_bytes_per_sec / (1024.0 * 1024.0);
    return cpu_percent * 1.0 + gpu_percent * 0.8 + disk_mb_s * 0.15;
}

void ProcessCollector::update_power_trends(std::vector<ProcessInfo>& processes) {
    const uint64_t tick = ++power_trend_tick_;
    for (auto& p : processes) {
        if (p.pid == 0) continue;
        p.power_usage = estimate_power_usage(p.cpu_percent, p.gpu_percent, p.disk_total_bytes_per_sec);
        const double score = estimate_power_score(p.cpu_percent, p.gpu_percent, p.disk_total_bytes_per_sec);
        const ProcessKey key{p.pid, p.create_time_100ns};
        auto& sample = power_trend_samples_[key];
        if (!sample.initialized) {
            sample.ema_score = score;
            sample.initialized = true;
            p.power_usage_trend = PowerUsageTrend::Stable;
        } else {
            const double hysteresis = std::max(0.5, sample.ema_score * 0.25);
            if (score > sample.ema_score + hysteresis) {
                p.power_usage_trend = PowerUsageTrend::Rising;
            } else if (score < sample.ema_score - hysteresis) {
                p.power_usage_trend = PowerUsageTrend::Falling;
            } else {
                p.power_usage_trend = PowerUsageTrend::Stable;
            }
            sample.ema_score = sample.ema_score * 0.7 + score * 0.3;
        }
        sample.last_tick = tick;
    }
    for (auto it = power_trend_samples_.begin(); it != power_trend_samples_.end();) {
        if (it->second.last_tick != tick) {
            it = power_trend_samples_.erase(it);
        } else {
            ++it;
        }
    }
}

void ProcessCollector::collect(
    std::vector<ProcessInfo>& out_processes,
    std::vector<ProcessGroup>& out_groups,
    const std::unordered_map<uint32_t, ProcessGpuUsage>* gpu_usage_by_pid,
    const std::unordered_map<uint32_t, ProcessNetworkRate>* net_rates_by_pid,
    bool fast_initial) {
    out_processes.clear();
    out_groups.clear();

    auto nt_query = get_nt_query_sys_info();
    if (!nt_query) {
        return;
    }

    // Matches WdcQueryProcessInformation @ 0x140099510:
    // Single NtQuerySystemInformation(SystemProcessInformation /*5*/) call;
    // on STATUS_INFO_LENGTH_MISMATCH, round needed size up to 4KB alignment.
    if (sys_info_buf_.size() < 512 * 1024) {
        sys_info_buf_.resize(512 * 1024);
    }

    ULONG ret_len = 0;
    NTSTATUS status = 0;
    constexpr ULONG kSystemProcessInformation = 5;

    for (int attempt = 0; attempt < 6; ++attempt) {
        status = nt_query(kSystemProcessInformation, sys_info_buf_.data(),
                          static_cast<ULONG>(sys_info_buf_.size()), &ret_len);
        if (status == kStatusInfoLengthMismatch) {
            const std::size_t aligned_need = (static_cast<std::size_t>(ret_len) + 0xFFFULL) & ~0xFFFULL;
            const std::size_t next_sz = (aligned_need > sys_info_buf_.size())
                                            ? aligned_need
                                            : (sys_info_buf_.size() * 2);
            sys_info_buf_.resize(next_sz);
        } else {
            break;
        }
    }
    if (status < 0) {
        return;
    }

    // Query DPC/ISR cycle time (PID 1 "System Interrupts") right alongside snapshot.
    uint64_t cur_dpc_isr_cycles = 0;
    const bool dpc_isr_ok = query_dpc_isr_cycle_time(cur_dpc_isr_cycles);
    uint64_t delta_dpc_isr_cycles = 0;
    if (dpc_isr_ok && has_prev_dpc_isr_ && cur_dpc_isr_cycles >= prev_dpc_isr_cycle_time_) {
        delta_dpc_isr_cycles = cur_dpc_isr_cycles - prev_dpc_isr_cycle_time_;
    }

    const uint64_t now_100ns = win::now_filetime_100ns();
    const uint64_t delta_wall_100ns = (last_sample_time_100ns_ > 0 && now_100ns > last_sample_time_100ns_)
                                          ? (now_100ns - last_sample_time_100ns_)
                                          : 0;
    const double delta_sec = static_cast<double>(delta_wall_100ns) / 1e7;

    auto visible_windows = enumerate_visible_windows();
    if (!fast_initial && !work_unit_query_) {
        work_unit_query_ = open_work_unit_query();
    }
    const auto work_units = (!fast_initial && work_unit_query_)
                                ? collect_work_units(static_cast<HANDLE>(work_unit_query_), work_unit_buf_)
                                : std::unordered_map<uint32_t, WorkUnitInfo>{};
    std::unordered_map<ProcessKey, PrevProcessSample, ProcessKeyHash> next_samples;
    next_samples.reserve(prev_samples_.size() + 32);
    std::unordered_set<ProcessKey, ProcessKeyHash> alive_keys;
    alive_keys.reserve(prev_samples_.size() + 32);

    struct PerProcMeta {
        uint64_t delta_cycles = 0;
        uint64_t tm_flags = 0;
        bool is_special_kernel = false;
    };
    std::vector<PerProcMeta> proc_meta;
    proc_meta.reserve(256);
    out_processes.reserve(256);

    uint64_t total_system_cycles = delta_dpc_isr_cycles;

    std::size_t offset = 0;
    while (offset + sizeof(KtmSystemProcessInfo) <= sys_info_buf_.size()) {
        const auto* spi = reinterpret_cast<const KtmSystemProcessInfo*>(sys_info_buf_.data() + offset);

        ProcessInfo info;
        info.pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spi->UniqueProcessId));
        info.parent_pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spi->InheritedFromUniqueProcessId));
        info.session_id = spi->SessionId;
        info.create_time_100ns = static_cast<uint64_t>(spi->CreateTime.QuadPart);

        PerProcMeta meta{};

        if (info.pid == 0) {
            info.name = "System Idle Process";
            info.display_name = "System Idle Process";
            info.user_name = "SYSTEM";
            info.integrity = IntegrityLevel::System;
            info.is_critical_system = true;
            meta.is_special_kernel = true;
            meta.tm_flags |= kFlagSpecialKernel;
        } else if (info.pid == 4) {
            info.name = "System";
            // Matches Taskmgr.exe UpdateProcess (0x140023e13): PID 4 displays as "ntoskrnl.exe".
            info.display_name = "ntoskrnl.exe";
            info.user_name = "SYSTEM";
            info.integrity = IntegrityLevel::System;
            info.is_critical_system = true;
            meta.is_special_kernel = true;
            meta.tm_flags |= kFlagSpecialKernel;
        } else if (spi->ImageName.Buffer && spi->ImageName.Length > 0) {
            info.name = win::wide_to_utf8(spi->ImageName.Buffer,
                                          static_cast<int>(spi->ImageName.Length / sizeof(wchar_t)));
        } else {
            info.name = "Unknown";
        }

        // Skip Memory Compression kernel pseudo-process (matches Taskmgr classification == 3 skip).
        // Still include its CycleTime delta in total_system_cycles so CPU percentages stay accurate.
        const bool is_mem_compression =
            (info.pid > 4 && win::to_lower_ascii(info.name) == "memory compression");

        ProcessKey key{info.pid, info.create_time_100ns};
        uint64_t d_cycles = 0;
        if (auto prev_it = prev_samples_.find(key); prev_it != prev_samples_.end()) {
            if (spi->CycleTime >= prev_it->second.cycle_time) {
                d_cycles = spi->CycleTime - prev_it->second.cycle_time;
            }
        }
        total_system_cycles += d_cycles;

        if (is_mem_compression) {
            alive_keys.insert(key);
            next_samples[key] = PrevProcessSample{
                spi->CycleTime,
                static_cast<uint64_t>(spi->KernelTime.QuadPart) + static_cast<uint64_t>(spi->UserTime.QuadPart),
                static_cast<uint64_t>(spi->ReadTransferCount.QuadPart),
                static_cast<uint64_t>(spi->WriteTransferCount.QuadPart)
            };
            if (spi->NextEntryOffset == 0) {
                break;
            }
            offset += spi->NextEntryOffset;
            continue;
        }

        info.thread_count = spi->NumberOfThreads;
        info.handle_count = spi->HandleCount;
        info.base_priority = spi->BasePriority;
        info.cycle_time = spi->CycleTime;
        info.page_fault_count = spi->PageFaultCount;
        info.virtual_size_bytes = static_cast<uint64_t>(spi->VirtualSize);

        // Matches WdcProcessMonitor::UpdateProcessMemUsage: strictly WorkingSetPrivateSize.
        info.working_set_bytes = static_cast<uint64_t>(spi->WorkingSetSize);
        info.private_working_set_bytes = (spi->WorkingSetPrivateSize.QuadPart > 0)
                                             ? static_cast<uint64_t>(spi->WorkingSetPrivateSize.QuadPart)
                                             : 0ULL;
        info.peak_working_set_bytes = static_cast<uint64_t>(spi->PeakWorkingSetSize);
        info.commit_bytes = static_cast<uint64_t>(spi->PagefileUsage);
        info.paged_pool_bytes = static_cast<uint64_t>(spi->QuotaPagedPoolUsage);
        info.non_paged_pool_bytes = static_cast<uint64_t>(spi->QuotaNonPagedPoolUsage);

        info.cpu_time_100ns = static_cast<uint64_t>(spi->KernelTime.QuadPart) +
                              static_cast<uint64_t>(spi->UserTime.QuadPart);
        info.io_read_bytes = static_cast<uint64_t>(spi->ReadTransferCount.QuadPart);
        info.io_write_bytes = static_cast<uint64_t>(spi->WriteTransferCount.QuadPart);
        info.io_other_bytes = static_cast<uint64_t>(spi->OtherTransferCount.QuadPart);
        info.io_read_ops = static_cast<uint64_t>(spi->ReadOperationCount.QuadPart);
        info.io_write_ops = static_cast<uint64_t>(spi->WriteOperationCount.QuadPart);
        info.io_other_ops = static_cast<uint64_t>(spi->OtherOperationCount.QuadPart);

        // Check if all threads are suspended (ThreadState == 5 Waiting && WaitReason == 5 Suspended).
        if (spi->NumberOfThreads > 0 && info.pid > 4) {
            const auto* threads = reinterpret_cast<const KtmSystemThreadInfo*>(
                reinterpret_cast<const uint8_t*>(spi) + sizeof(KtmSystemProcessInfo));
            const std::size_t max_bytes = sys_info_buf_.size() - offset - sizeof(KtmSystemProcessInfo);
            if (static_cast<std::size_t>(spi->NumberOfThreads) * sizeof(KtmSystemThreadInfo) <= max_bytes) {
                bool all_suspended = true;
                for (ULONG t = 0; t < spi->NumberOfThreads; ++t) {
                    if (!(threads[t].ThreadState == 5 && threads[t].WaitReason == 5)) {
                        all_suspended = false;
                        break;
                    }
                }
                if (all_suspended) {
                    info.status = ProcessStatus::Suspended;
                }
            }
        }

        alive_keys.insert(key);
        meta.delta_cycles = d_cycles;

        if (delta_sec > 0.0) {
            if (auto prev_it = prev_samples_.find(key); prev_it != prev_samples_.end()) {
                const uint64_t d_read = (info.io_read_bytes >= prev_it->second.io_read_bytes)
                                            ? (info.io_read_bytes - prev_it->second.io_read_bytes)
                                            : 0;
                const uint64_t d_write = (info.io_write_bytes >= prev_it->second.io_write_bytes)
                                             ? (info.io_write_bytes - prev_it->second.io_write_bytes)
                                             : 0;
                info.disk_read_bytes_per_sec = static_cast<double>(d_read) / delta_sec;
                info.disk_write_bytes_per_sec = static_cast<double>(d_write) / delta_sec;
                info.disk_total_bytes_per_sec = info.disk_read_bytes_per_sec + info.disk_write_bytes_per_sec;
            }
        }
        next_samples[key] = PrevProcessSample{info.cycle_time, info.cpu_time_100ns, info.io_read_bytes, info.io_write_bytes};

        if (info.pid > 4) {
            HANDLE raw_h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, info.pid);
            if (raw_h) {
                win::UniqueHandle hproc(raw_h);

                info.priority = map_priority_class(::GetPriorityClass(hproc.get()));
                info.gdi_object_count = ::GetGuiResources(hproc.get(), GR_GDIOBJECTS);
                info.user_object_count = ::GetGuiResources(hproc.get(), GR_USEROBJECTS);

                PROCESS_POWER_THROTTLING_STATE throttle{};
                throttle.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
                if (::GetProcessInformation(hproc.get(), ProcessPowerThrottling, &throttle, sizeof(throttle))) {
                    // Exact Win11 Taskmgr UpdateEcoMode (0x14002498C):
                    // Efficiency Mode requires BOTH EcoQoS throttling enabled AND IDLE_PRIORITY_CLASS (0x40).
                    const bool eco_qos =
                        ((throttle.ControlMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0) &&
                        ((throttle.StateMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0);
                    info.is_efficiency_mode = eco_qos && (::GetPriorityClass(hproc.get()) == IDLE_PRIORITY_CLASS);
                }

                auto cache_it = static_cache_.find(key);
                if (cache_it == static_cache_.end()) {
                    if (fast_initial) {
                        wchar_t path_buf[1024]{};
                        DWORD path_len = 1024;
                        if (::QueryFullProcessImageNameW(hproc.get(), 0, path_buf, &path_len) && path_len > 0) {
                            info.image_path = win::wide_to_utf8(path_buf, static_cast<int>(path_len));
                            info.is_windows_os_binary =
                                is_under_windows_dir_non_driverstore(win::to_lower_ascii(info.image_path));
                        }
                        info.aumid = query_process_aumid(hproc.get());
                        if (!info.is_critical_system) {
                            info.is_critical_system = query_process_break_on_termination(hproc.get(), info.pid);
                        }
                        info.display_name = info.name;
                    } else {
                        StaticProcessCache sc;

                        wchar_t path_buf[1024]{};
                        DWORD path_len = 1024;
                        if (::QueryFullProcessImageNameW(hproc.get(), 0, path_buf, &path_len) && path_len > 0) {
                            std::wstring wpath(path_buf, path_len);
                            sc.image_path = win::wide_to_utf8(wpath);
                            std::string lower_path = win::to_lower_ascii(sc.image_path);
                            auto vit = version_cache_.find(lower_path);
                            if (vit == version_cache_.end()) {
                                auto ver = win::query_file_version_strings(wpath);
                                CachedVersionInfo cvi;
                                auto trim_ws = [](const std::string& s) {
                                    size_t b = 0;
                                    while (b < s.size() && static_cast<unsigned char>(s[b]) <= 0x20u) ++b;
                                    size_t e = s.size();
                                    while (e > b && static_cast<unsigned char>(s[e - 1]) <= 0x20u) --e;
                                    return s.substr(b, e - b);
                                };
                                const std::string clean_desc = trim_ws(ver.file_description);
                                cvi.display_name = !clean_desc.empty() ? clean_desc : info.name;
                                // Exact Win11 TaskManagerDataLayer ShellAPIs::GetShortcutDisplayName @ 0x180073D10:
                                // Tries GetShortcutForProcess(pid) first, then GetBestShortcutAndAppIDForAppPath(path).
                                {
                                    const std::string sm = trim_ws(resolve_start_menu_app_name(info.pid, sc.image_path));
                                    if (!sm.empty()) {
                                        cvi.display_name = sm;
                                    }
                                }
                                cvi.publisher = ver.company_name;
                                const std::string pub_low = win::to_lower_ascii(ver.company_name);
                                const std::string prod_low = win::to_lower_ascii(ver.product_name);
                                cvi.is_windows_os_binary =
                                    is_under_windows_dir_non_driverstore(lower_path) &&
                                    pub_low.find("microsoft") != std::string::npos &&
                                    prod_low.find("windows") != std::string::npos;
                                vit = version_cache_.emplace(std::move(lower_path), std::move(cvi)).first;
                            }
                            sc.display_name = vit->second.display_name;
                            sc.publisher = vit->second.publisher;
                            sc.is_windows_os_binary = vit->second.is_windows_os_binary;
                        } else {
                            sc.display_name = (info.pid > 4 && is_kernel_virtual_process_name(info.name))
                                                  ? get_ntoskrnl_file_description()
                                                  : info.name;
                        }

                        sc.command_line = query_command_line(hproc.get());
                        query_token_info(hproc.get(), sc.user_name, sc.is_elevated, sc.is_uac_virtualized, sc.integrity);

                        PROCESS_MITIGATION_DEP_POLICY dep{};
                        if (::GetProcessMitigationPolicy(hproc.get(), ProcessDEPPolicy, &dep, sizeof(dep))) {
                            sc.dep_enabled = (dep.Enable != 0);
                        }

                        using IsWow64Process2Fn = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
                        static const auto pIsWow64Process2 = []() -> IsWow64Process2Fn {
                            HMODULE hk32 = ::GetModuleHandleW(L"kernel32.dll");
                            return hk32 ? reinterpret_cast<IsWow64Process2Fn>(
                                              ::GetProcAddress(hk32, "IsWow64Process2"))
                                        : nullptr;
                        }();
                        USHORT proc_machine = IMAGE_FILE_MACHINE_UNKNOWN;
                        USHORT native_machine = IMAGE_FILE_MACHINE_UNKNOWN;
                        if (pIsWow64Process2 && pIsWow64Process2(hproc.get(), &proc_machine, &native_machine)) {
                            USHORT effective = (proc_machine != IMAGE_FILE_MACHINE_UNKNOWN) ? proc_machine : native_machine;
                            if (effective == IMAGE_FILE_MACHINE_I386) {
                                sc.arch = ProcessArchitecture::X86;
                            } else if (effective == IMAGE_FILE_MACHINE_AMD64) {
                                sc.arch = ProcessArchitecture::X64;
                            } else if (effective == IMAGE_FILE_MACHINE_ARM64) {
                                sc.arch = ProcessArchitecture::Arm64;
                            }
                        } else {
                            BOOL is_wow64 = FALSE;
                            if (::IsWow64Process(hproc.get(), &is_wow64)) {
                                if (is_wow64) {
                                    sc.arch = ProcessArchitecture::X86;
                                } else {
                                    SYSTEM_INFO si{};
                                    ::GetNativeSystemInfo(&si);
                                    if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) {
                                        sc.arch = ProcessArchitecture::X64;
                                    } else if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) {
                                        sc.arch = ProcessArchitecture::Arm64;
                                    } else if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL) {
                                        sc.arch = ProcessArchitecture::X86;
                                    }
                                }
                            }
                        }

                        // Query AUMID independently (TmGetAppIDForProcess)
                        sc.aumid = query_process_aumid(hproc.get());

                        if (auto pkg_fn = get_package_full_name_fn()) {
                            UINT32 pkg_len = 0;
                            LONG pkg_rc = pkg_fn(hproc.get(), &pkg_len, nullptr);
                            if (pkg_rc == ERROR_INSUFFICIENT_BUFFER && pkg_len > 1 && pkg_len < 512) {
                                std::wstring pkg_buf(pkg_len, L'\0');
                                if (pkg_fn(hproc.get(), &pkg_len, pkg_buf.data()) == ERROR_SUCCESS) {
                                    while (!pkg_buf.empty() && pkg_buf.back() == L'\0') {
                                        pkg_buf.pop_back();
                                    }
                                    sc.package_full_name = win::wide_to_utf8(pkg_buf);
                                }
                            }
                        }
                        // Exact Win11 Taskmgr TmCheckImmersiveProcess (0x14005581C):
                        // Calls user32.dll ordinal #2521 (GetProcessUIContextInformation):
                        //   0 = PROCESS_UICONTEXT_DESKTOP
                        //   1 = PROCESS_UICONTEXT_IMMERSIVE        (0x100000 -> true UWP immersive process)
                        //   2 = PROCESS_UICONTEXT_IMMERSIVE_BROKER (0x200000 -> RuntimeBroker / ApplicationFrameHost)
                        using GetProcessUIContextInformationFn = BOOL(WINAPI*)(HANDLE, ULONG64*);
                        static const auto pGetUiCtx = []() -> GetProcessUIContextInformationFn {
                            HMODULE huser32 = ::GetModuleHandleW(L"user32.dll");
                            if (!huser32) huser32 = ::LoadLibraryW(L"user32.dll");
                            return huser32
                                ? reinterpret_cast<GetProcessUIContextInformationFn>(
                                      ::GetProcAddress(huser32, MAKEINTRESOURCEA(2521)))
                                : nullptr;
                        }();
                        ULONG64 ui_ctx = 0;
                        if (pGetUiCtx && pGetUiCtx(hproc.get(), &ui_ctx)) {
                            // PROCESS_UICONTEXT_INFORMATION: low 32 bits = processUIContext, high 32 bits = dwFlags.
                            const DWORD ui_ctx_kind = static_cast<DWORD>(ui_ctx & 0xFFFFFFFFULL);
                            sc.is_immersive = (ui_ctx_kind == 1);
                            sc.is_immersive_broker = (ui_ctx_kind == 2);
                        } else {
                            sc.is_immersive = (::IsImmersiveProcess(hproc.get()) != FALSE);
                            sc.is_immersive_broker = false;
                        }

                        if (!sc.is_immersive_broker && (!sc.aumid.empty() || !sc.package_full_name.empty())) {
                            std::string uwp_name = resolve_aumid_display_name(sc.aumid);
                            if (uwp_name.empty() && !sc.package_full_name.empty()) {
                                uwp_name = resolve_uwp_display_name(sc.package_full_name);
                            }
                            if (!uwp_name.empty()) {
                                sc.display_name = std::move(uwp_name);
                            }
                        }

                        if (!sc.is_immersive && sc.package_full_name.empty()) {
                            sc.is_critical_system = query_process_break_on_termination(hproc.get(), info.pid);
                        }

                        if (sc.arch == ProcessArchitecture::X86 && is_64bit_windows() && !sc.display_name.empty()) {
                            // Exact Win11 24H2 Taskmgr.exe UpdateApplicationSpecificDetails (0x14002D8BB):
                            // Before calling AppendWowSuffixToFriendlyName, Taskmgr compares the resolved
                            // friendly name against the default exe stem (PathRemoveExtensionW(exe_name));
                            // when they are equal (e.g. Everything.exe -> "Everything"), it skips appending "(32-bit)".
                            std::string exe_stem = info.name;
                            if (exe_stem.size() > 4 &&
                                win::to_lower_ascii(exe_stem.substr(exe_stem.size() - 4)) == ".exe") {
                                exe_stem.resize(exe_stem.size() - 4);
                            }
                            const std::string tag = KTMT("(32-bit)");
                            if (win::to_lower_ascii(sc.display_name) != win::to_lower_ascii(exe_stem) &&
                                sc.display_name.find(tag) == std::string::npos) {
                                sc.display_name += " " + tag;
                            }
                        }

                        cache_it = static_cache_.emplace(key, std::move(sc)).first;
                    }
                }

                if (cache_it != static_cache_.end()) {
                    const auto& sc = cache_it->second;
                    info.image_path = sc.image_path;
                    info.display_name = sc.display_name;
                    info.publisher = sc.publisher;
                    info.command_line = sc.command_line;
                    info.user_name = sc.user_name;
                    info.package_full_name = sc.package_full_name;
                    info.aumid = sc.aumid;
                    info.arch = sc.arch;
                    info.integrity = sc.integrity;
                    info.is_elevated = sc.is_elevated;
                    info.is_uac_virtualized = sc.is_uac_virtualized;
                    info.is_immersive = sc.is_immersive;
                    info.is_immersive_broker = sc.is_immersive_broker;
                    info.is_critical_system = sc.is_critical_system;
                    info.is_windows_os_binary = sc.is_windows_os_binary;
                    info.dep_enabled = sc.dep_enabled;
                }
            }
        }

        // Kernel pseudo-processes (e.g. Registry, Secure System): no user-mode .exe image.
        if (info.pid > 4 && info.image_path.empty() && is_kernel_virtual_process_name(info.name)) {
            meta.is_special_kernel = true;
            meta.tm_flags |= kFlagSpecialKernel;
            info.is_critical_system = true;
            if (info.display_name.empty()) {
                info.display_name = get_ntoskrnl_file_description();
            }
        } else if (info.display_name.empty()) {
            info.display_name = info.name;
        }

        if (gpu_usage_by_pid) {
            auto git = gpu_usage_by_pid->find(info.pid);
            if (git != gpu_usage_by_pid->end()) {
                info.gpu_percent = git->second.gpu_percent;
                info.gpu_dedicated_bytes = git->second.dedicated_bytes;
                info.gpu_shared_bytes = git->second.shared_bytes;
                info.gpu_engine = git->second.top_engine;
            }
        }

        if (net_rates_by_pid) {
            auto nit = net_rates_by_pid->find(info.pid);
            if (nit != net_rates_by_pid->end()) {
                info.network_send_bytes_per_sec = nit->second.send_bytes_per_sec;
                info.network_recv_bytes_per_sec = nit->second.recv_bytes_per_sec;
                info.network_bytes_per_sec = nit->second.total_bytes_per_sec;
            }
        }

        if (auto wuit = work_units.find(info.pid); wuit != work_units.end()) {
            info.work_unit_kind = wuit->second.kind;
            info.work_unit_title = wuit->second.title;
        } else {
            const std::string low_name = win::to_lower_ascii(info.name);
            if (low_name == "msedge.exe" && !info.command_line.empty()) {
                const std::string low_cmd = win::to_lower_ascii(info.command_line);
                if (low_cmd.find("--type=crashpad-handler") != std::string::npos) {
                    info.work_unit_kind = 100; // Crashpad (Taskmgr.exe sub_1400C9870 -> icon 0x781F / 0x7829)
                    info.work_unit_title = "Crashpad";
                }
            }
        }

        if (auto win_it = visible_windows.by_pid.find(info.pid);
            win_it != visible_windows.by_pid.end() && !win_it->second.windows.empty()) {
            info.has_visible_window = true;
            meta.tm_flags |= win_it->second.subgroup_mask;
            info.windows = std::move(win_it->second.windows);
            for (const auto& w : info.windows) {
                if (!w.is_responding) {
                    info.status = ProcessStatus::NotResponding;
                    break;
                }
            }
        } else if (!info.aumid.empty()) {
            if (auto ait = visible_windows.detached_by_aumid.find(win::to_lower_ascii(info.aumid));
                ait != visible_windows.detached_by_aumid.end() && !ait->second.windows.empty()) {
                info.has_visible_window = true;
                meta.tm_flags |= ait->second.subgroup_mask;
                info.windows = std::move(ait->second.windows);
                for (const auto& w : info.windows) {
                    if (!w.is_responding) {
                        info.status = ProcessStatus::NotResponding;
                        break;
                    }
                }
            }
        }

        out_processes.push_back(std::move(info));
        proc_meta.push_back(meta);

        if (spi->NextEntryOffset == 0) {
            break;
        }
        offset += spi->NextEntryOffset;
    }

    // Pass 2: compute CycleTime-based CPU% for all processes + DPC/ISR ("System Interrupts"),
    // and build the AUMID -> visible window count map (monitor +0x3888).
    last_dpc_isr_cpu_percent_ = compute_cycle_cpu_percent(delta_dpc_isr_cycles, total_system_cycles);
    if (dpc_isr_ok) {
        prev_dpc_isr_cycle_time_ = cur_dpc_isr_cycles;
        has_prev_dpc_isr_ = true;
    }

    std::unordered_map<std::string, uint32_t> aumid_window_count;
    for (std::size_t i = 0; i < out_processes.size(); ++i) {
        auto& info = out_processes[i];
        info.cpu_percent = compute_cycle_cpu_percent(proc_meta[i].delta_cycles, total_system_cycles);
        info.power_usage = estimate_power_usage(info.cpu_percent, info.gpu_percent, info.disk_total_bytes_per_sec);

        if (!info.aumid.empty() && !info.windows.empty()) {
            aumid_window_count[win::to_lower_ascii(info.aumid)] += static_cast<uint32_t>(info.windows.size());
        }
    }

    // Pass 3: classify every process via Taskmgr.exe SetProcessItemGroup @ 0x14004D11C.
    const auto scm_pids = fast_initial ? ScmServicePids{} : query_active_scm_pids();
    uint32_t scm_pid = 0;
    if (!scm_pids.all_service_pids.empty()) {
        std::unordered_map<uint32_t, uint32_t> parent_votes;
        uint32_t best_votes = 0;
        for (const auto& info : out_processes) {
            if (info.parent_pid > 4 && scm_pids.all_service_pids.count(info.pid) > 0) {
                const uint32_t v = ++parent_votes[info.parent_pid];
                if (v > best_votes) {
                    best_votes = v;
                    scm_pid = info.parent_pid;
                }
            }
        }
    }

    for (std::size_t i = 0; i < out_processes.size(); ++i) {
        auto& info = out_processes[i];
        uint64_t f = proc_meta[i].tm_flags;

        // Populate ResolveImagePath_Desktop flags (+0x4C8)
        if (is_tm_path(info.image_path)) {
            f |= kFlagTaskMgr;
        } else if (is_explorer_path(info.image_path)) {
            f |= kFlagExplorer;
        } else if (info.session_id == own_session_id_ && is_sidebar_path(info.image_path)) {
            f |= kFlagSidebar;
        }
        if (is_picker_host_path(info.image_path)) {
            f |= kFlagPickerHost;
        }
        if (info.is_immersive || !info.package_full_name.empty()) {
            f |= kFlagImmersive1;
        }

        const bool is_bg_broker = is_background_broker_path(info.image_path, info.name);
        const bool is_critical =
            proc_meta[i].is_special_kernel ||
            info.pid == 0 || info.pid == 4 ||
            (scm_pid > 4 && info.pid == scm_pid) ||
            is_critical_process_path(info.image_path) ||
            (info.image_path.empty() && is_critical_process_name_fallback(info.name)) ||
            info.is_critical_system ||
            (info.image_path.empty() && !info.has_visible_window && scm_pids.share_service_pids.count(info.pid) > 0);

        // Exact SetProcessItemGroup decision chain (§6):
        if (f & kFlagExplorer) {
            // explorer.exe: visible window (File Explorer) or hosted service -> Apps; otherwise -> Windows processes.
            const bool has_explorer_items = info.has_visible_window || (scm_pids.all_service_pids.count(info.pid) > 0);
            info.category = has_explorer_items ? ProcessCategory::App : ProcessCategory::Windows;
        } else if (info.pid == own_pid_) {
            // Task Manager itself is unconditionally in Apps.
            info.category = ProcessCategory::App;
        } else if (f & kFlagWindowFrame) {
            // Qualifying visible unowned desktop/immersive window frame -> Apps.
            info.category = ProcessCategory::App;
        } else if (f & kFlagPickerHost) {
            info.category = ProcessCategory::Background;
        } else if (f & kFlagSidebar) {
            info.category = ProcessCategory::App;
        } else if (is_critical) {
            info.category = ProcessCategory::Windows;
        } else if (is_bg_broker) {
            info.category = ProcessCategory::Background;
        } else if (!info.aumid.empty()) {
            auto ait = aumid_window_count.find(win::to_lower_ascii(info.aumid));
            info.category = (ait != aumid_window_count.end() && ait->second > 0)
                                ? ProcessCategory::App
                                : ProcessCategory::Background;
        } else {
            info.category = ProcessCategory::Background;
        }
    }

    for (auto it = static_cache_.begin(); it != static_cache_.end();) {
        if (alive_keys.count(it->first) == 0) {
            it = static_cache_.erase(it);
        } else {
            ++it;
        }
    }

    prev_samples_ = std::move(next_samples);
    last_sample_time_100ns_ = now_100ns;

    out_groups = build_process_groups(out_processes);
    append_system_pseudo_groups(out_groups, last_dpc_isr_cpu_percent_);

    // Prevent transient NT/PerfLib query spikes from pinning multi-MB buffers permanently
    if (work_unit_buf_.capacity() > 2u * 1024u * 1024u) {
        std::vector<uint8_t>().swap(work_unit_buf_);
    }
    if (sys_info_buf_.capacity() > 4u * 1024u * 1024u) {
        std::vector<uint8_t>().swap(sys_info_buf_);
    }
}

void ProcessCollector::append_system_pseudo_groups(
    std::vector<ProcessGroup>& groups,
    double dpc_isr_cpu_percent) {
    // Matches Taskmgr.exe IS_FAKE_PID / HasDisabledOperations (Feature 59416109 ON):
    // - PID 1: "System Interrupts" with CPU% from WdcGetDpcIsrCycleTime (GetProcessorSystemCycleTime).
    // - PID -2 (0xFFFFFFFE): "Temporary Process" zero-data placeholder.
    {
        ProcessGroup sys_irq;
        sys_irq.group_key = "fake:1";
        sys_irq.name = KTMT("System Interrupts");
        sys_irq.category = ProcessCategory::Windows;
        sys_irq.primary_pid = 1;
        sys_irq.cpu_percent = dpc_isr_cpu_percent;
        sys_irq.power_usage = estimate_power_usage(dpc_isr_cpu_percent, 0.0, 0.0);
        sys_irq.child_pids.push_back(1);
        groups.push_back(std::move(sys_irq));
    }
    {
        ProcessGroup temp_proc;
        temp_proc.group_key = "fake:-2";
        temp_proc.name = KTMT("Temporary Process");
        temp_proc.category = ProcessCategory::Windows;
        temp_proc.primary_pid = 0xFFFFFFFEu;
        temp_proc.child_pids.push_back(0xFFFFFFFEu);
        groups.push_back(std::move(temp_proc));
    }
}

std::vector<ProcessGroup> ProcessCollector::build_process_groups(const std::vector<ProcessInfo>& processes) {
    std::vector<ProcessGroup> groups;
    const std::size_t n = processes.size();
    std::unordered_map<uint32_t, std::size_t> pid_to_proc_idx;
    pid_to_proc_idx.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        pid_to_proc_idx.emplace(processes[i].pid, i);
    }

    DWORD shell_pid = 0;
    if (HWND h_shell = ::GetShellWindow()) {
        ::GetWindowThreadProcessId(h_shell, &shell_pid);
    }

    // Matches TaskManagerDataLayer.dll sub_18004322C (AggregatorType == 2: Non-Aggregatable)
    // and sub_180045AA4 (CanBeParentInAggregation returns false when AggregatorType == 2):
    // 14 critical paths, Explorer.exe, WerFault.exe, kernel/Windows processes, and desktop Shell.
    auto is_non_aggregatable = [&](const ProcessInfo& proc) noexcept -> bool {
        if (proc.pid <= 4 ||
            proc.pid == shell_pid ||
            proc.category == ProcessCategory::Windows ||
            proc.is_critical_system ||
            is_critical_process_path(proc.image_path) ||
            (proc.image_path.empty() && is_critical_process_name_fallback(proc.name)) ||
            is_non_aggregatable_path(proc.image_path)) {
            return true;
        }
        return false;
    };

    auto is_auxiliary_host = [](const ProcessInfo& p) noexcept -> bool {
        return is_runtime_broker_process(p) || is_background_broker_path(p.image_path, p.name);
    };

    // Matches sub_180045B30: prefer non-RuntimeBroker/non-auxiliary host, then earliest create_time.
    auto is_better_pkg_root = [&](const ProcessInfo& a, const ProcessInfo& b) noexcept -> bool {
        const bool a_aux = is_auxiliary_host(a);
        const bool b_aux = is_auxiliary_host(b);
        if (a_aux != b_aux) {
            return !a_aux;
        }
        if (a.has_visible_window != b.has_visible_window) {
            return a.has_visible_window;
        }
        if (a.create_time_100ns != b.create_time_100ns) {
            return a.create_time_100ns < b.create_time_100ns;
        }
        return a.pid < b.pid;
    };

    // Stage 3 (sub_1800436E4 + visible-app count via AppxManifest.xml):
    // Excludes Notepad.exe explicitly (matches sub_1800436E4 @ 0x18004372A).
    // Counts visible apps (VisualElements without AppListEntry="none") from the package's AppxManifest.xml:
    // - Single-app packages (visible_apps <= 1, e.g. Microsoft.WindowsStore, OpenAI.Codex/ChatGPT)
    //   group by PackageFamilyName.
    // - Multi-app packages (visible_apps > 1, e.g. MicrosoftWindows.Client.CBS) split by AUMID.
    // Falls back to distinct non-auxiliary AUMID count if the manifest is unavailable (e.g. unit tests).
    std::unordered_map<std::string, std::unordered_set<std::string>> pkg_aumids;
    for (const auto& p : processes) {
        if (!p.package_full_name.empty() && !p.aumid.empty() && !is_auxiliary_host(p)) {
            pkg_aumids[win::to_lower_ascii(p.package_full_name)].insert(win::to_lower_ascii(p.aumid));
        }
    }

    auto compute_package_key = [&](const ProcessInfo& p) -> std::string {
        if (p.package_full_name.empty() || is_non_aggregatable(p)) {
            return {};
        }
        // Matches sub_1800436E4: Notepad.exe is excluded from package aggregation.
        if (win::to_lower_ascii(p.name) == "notepad.exe") {
            return {};
        }
        const std::string pfn = extract_package_family_name(p.package_full_name);
        const int vis_apps = query_package_visible_app_count(p.package_full_name);
        bool multi_app_pkg = false;
        if (vis_apps >= 0) {
            multi_app_pkg = (vis_apps > 1);
        } else {
            const std::string low_pkg = win::to_lower_ascii(p.package_full_name);
            auto ait = pkg_aumids.find(low_pkg);
            multi_app_pkg = (ait != pkg_aumids.end() && ait->second.size() > 1);
        }
        if (multi_app_pkg && !p.aumid.empty()) {
            return "aumid:" + win::to_lower_ascii(p.aumid);
        }
        return "pfn:" + pfn;
    };

    // Map each packaged key to its chosen root process index (sub_180045B30).
    std::unordered_map<std::string, std::size_t> pkg_root_idx;
    std::vector<std::string> proc_pkg_key(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (processes[i].pid == 0) continue;
        std::string pk = compute_package_key(processes[i]);
        if (!pk.empty()) {
            auto it = pkg_root_idx.find(pk);
            if (it == pkg_root_idx.end() || is_better_pkg_root(processes[i], processes[it->second])) {
                pkg_root_idx[pk] = i;
            }
            proc_pkg_key[i] = std::move(pk);
        }
    }

    // Stage 4 (sub_180042C78 + sub_18003F8BC + sub_180051114): Ancestry aggregation.
    // For each process, determine its direct aggregation parent index (or self if root).
    std::vector<std::size_t> agg_parent(n);
    for (std::size_t i = 0; i < n; ++i) {
        agg_parent[i] = i;
    }

    for (std::size_t i = 0; i < n; ++i) {
        const auto& child = processes[i];
        if (child.pid == 0 || is_non_aggregatable(child)) {
            continue;
        }
        // Packaged (Type 3) processes attach to their package root and NEVER fall through
        // into Ancestry aggregation (Type 0) — matches sub_180045A6C(proc, 0) in sub_180042C78.
        if (!proc_pkg_key[i].empty()) {
            const std::size_t root_i = pkg_root_idx[proc_pkg_key[i]];
            if (root_i != i) {
                agg_parent[i] = root_i;
            }
            continue;
        }
        // Check direct OS parent (sub_180042C78).
        if (child.parent_pid <= 4 || child.parent_pid == child.pid) {
            continue;
        }
        auto pit = pid_to_proc_idx.find(child.parent_pid);
        if (pit == pid_to_proc_idx.end()) {
            continue;
        }
        const std::size_t p_idx = pit->second;
        const auto& parent = processes[p_idx];

        // sub_180045AA4: Type 2 (non-aggregatable) processes cannot be aggregation parents.
        if (is_non_aggregatable(parent)) {
            continue;
        }
        // sub_180042C78: parent.create_time < child.create_time prevents PID-reuse mis-attachment.
        // (Allow 0 == 0 for synthetic unit tests that don't populate create_time_100ns.)
        if (parent.create_time_100ns != 0 && child.create_time_100ns != 0 &&
            !(parent.create_time_100ns < child.create_time_100ns)) {
            continue;
        }
        // Packaged parent apps (e.g. WindowsTerminal.exe) do not absorb non-packaged desktop children (e.g. powershell.exe).
        if (child.package_full_name.empty() && !parent.package_full_name.empty()) {
            continue;
        }
        // sub_18003F8BC + sub_180051114 (0x180042E1B passes [rsi+0x10] = child PID):
        // - Same executable name -> always attach to parent.
        // - Different executable name -> attach ONLY if CHILD has NO visible windows!
        const bool same_exe = (win::to_lower_ascii(parent.name) == win::to_lower_ascii(child.name));
        if (!same_exe && child.has_visible_window) {
            continue;
        }
        agg_parent[i] = p_idx;
    }

    auto resolve_root_idx = [&](std::size_t idx) noexcept -> std::size_t {
        std::size_t cur = idx;
        for (int depth = 0; depth < 32 && agg_parent[cur] != cur; ++depth) {
            cur = agg_parent[cur];
        }
        return cur;
    };

    std::unordered_map<std::string, std::size_t> key_to_idx;
    key_to_idx.reserve(n);

    for (std::size_t i = 0; i < n; ++i) {
        const auto& p = processes[i];
        if (p.pid == 0) {
            continue;
        }

        const std::size_t root_i = resolve_root_idx(i);
        const auto& root_proc = processes[root_i];

        std::string base_key;
        if (!proc_pkg_key[root_i].empty()) {
            base_key = proc_pkg_key[root_i];
        } else {
            base_key = "tree:" + std::to_string(root_proc.pid);
        }

        auto it = key_to_idx.find(base_key);
        if (it == key_to_idx.end()) {
            ProcessGroup g;
            g.group_key = base_key;
            g.name = !root_proc.display_name.empty() ? root_proc.display_name : root_proc.name;
            g.primary_image_path = root_proc.image_path;
            g.category = p.category;
            g.primary_pid = root_proc.pid;
            g.cpu_percent = p.cpu_percent;
            g.memory_bytes = p.private_working_set_bytes;
            g.disk_bytes_per_sec = p.disk_total_bytes_per_sec;
            g.network_bytes_per_sec = p.network_bytes_per_sec;
            g.gpu_percent = p.gpu_percent;
            g.any_suspended = (p.status == ProcessStatus::Suspended);
            g.any_not_responding = (p.status == ProcessStatus::NotResponding);
            g.any_efficiency_mode = p.is_efficiency_mode;
            g.all_efficiency_mode = p.is_efficiency_mode;
            g.child_pids.push_back(p.pid);

            key_to_idx.emplace(std::move(base_key), groups.size());
            groups.push_back(std::move(g));
        } else {
            auto& g = groups[it->second];

            // Matches _SetAggregatorItemGroup @ 0x14008D87C:
            // Aggregator category is the minimum of all member categories (App=0 < Background=1 < Windows=2).
            if (static_cast<uint8_t>(p.category) < static_cast<uint8_t>(g.category)) {
                g.category = p.category;
            }

            const ProcessInfo* cur_primary = nullptr;
            if (auto cpit = pid_to_proc_idx.find(g.primary_pid); cpit != pid_to_proc_idx.end()) {
                cur_primary = &processes[cpit->second];
            }
            const bool cur_is_aux = cur_primary && is_auxiliary_host(*cur_primary);
            const bool cand_is_aux = is_auxiliary_host(p);
            const bool should_promote =
                !cur_primary ||
                (!cur_primary->has_visible_window && p.has_visible_window) ||
                (cur_is_aux && !cand_is_aux && !cur_primary->has_visible_window) ||
                (static_cast<uint8_t>(p.category) < static_cast<uint8_t>(cur_primary->category) &&
                 !cur_primary->has_visible_window);
            if (should_promote) {
                g.primary_pid = p.pid;
                if (!p.image_path.empty()) {
                    g.primary_image_path = p.image_path;
                }
                if (!p.display_name.empty()) {
                    g.name = p.display_name;
                }
            }

            g.cpu_percent += p.cpu_percent;
            g.memory_bytes += p.private_working_set_bytes;
            g.disk_bytes_per_sec += p.disk_total_bytes_per_sec;
            g.network_bytes_per_sec += p.network_bytes_per_sec;
            g.gpu_percent += p.gpu_percent;
            // Native Task Manager only marks an aggregator row as "Suspended" when ALL
            // member processes in the group are suspended (not just 1 helper child).
            g.any_suspended = g.any_suspended && (p.status == ProcessStatus::Suspended);
            g.any_not_responding = g.any_not_responding || (p.status == ProcessStatus::NotResponding);
            g.any_efficiency_mode = g.any_efficiency_mode || p.is_efficiency_mode;
            g.all_efficiency_mode = g.all_efficiency_mode && p.is_efficiency_mode;
            g.child_pids.push_back(p.pid);
        }
    }

    // Apply friendly group names (Explorer / window relaunch display name / Start Menu shortcut),
    // and finalize aggregator suspended state using native uiContext (ignoring PROCESS_UICONTEXT_IMMERSIVE_BROKER
    // processes which are outside PLM suspension).
    for (auto& g : groups) {
        if (g.child_pids.size() > 1) {
            bool has_non_broker = false;
            bool all_non_broker_suspended = true;
            for (uint32_t cpid : g.child_pids) {
                auto cpit = pid_to_proc_idx.find(cpid);
                if (cpit == pid_to_proc_idx.end()) continue;
                const auto& cp = processes[cpit->second];
                if (!cp.is_immersive_broker) {
                    has_non_broker = true;
                    if (cp.status != ProcessStatus::Suspended) {
                        all_non_broker_suspended = false;
                    }
                }
            }
            if (has_non_broker) {
                g.any_suspended = all_non_broker_suspended;
            }
        }
        if (auto pit = pid_to_proc_idx.find(g.primary_pid); pit != pid_to_proc_idx.end()) {
            const auto& prim = processes[pit->second];
            if (g.category == ProcessCategory::App && prim.package_full_name.empty()) {
                if (is_explorer_path(prim.image_path) && prim.has_visible_window) {
                    g.name = KTMT("File Explorer");
                } else {
                    std::string relaunch_name;
                    if (prim.has_visible_window && !prim.windows.empty()) {
                        relaunch_name = resolve_window_relaunch_display_name(
                            prim.windows.front().hwnd, prim.create_time_100ns);
                    }
                    if (!relaunch_name.empty()) {
                        g.name = std::move(relaunch_name);
                    } else {
                        const std::string sm_name = resolve_start_menu_app_name(g.primary_pid, g.primary_image_path);
                        if (!sm_name.empty()) {
                            g.name = sm_name;
                        }
                    }
                }
            }
        }
        if (g.cpu_percent > 100.0) g.cpu_percent = 100.0;
        if (g.gpu_percent > 100.0) g.gpu_percent = 100.0;
        g.power_usage = estimate_power_usage(g.cpu_percent, g.gpu_percent, g.disk_bytes_per_sec);

        // GPU engine: the dominant engine among group members; power trend: that of the
        // member with the highest estimated power score.
        const ProcessInfo* top_gpu_proc = nullptr;
        const ProcessInfo* top_power_proc = nullptr;
        double top_power_score = -1.0;
        for (uint32_t cpid : g.child_pids) {
            auto cpit = pid_to_proc_idx.find(cpid);
            if (cpit == pid_to_proc_idx.end()) continue;
            const auto& cp = processes[cpit->second];
            if (!cp.gpu_engine.empty() && cp.gpu_percent > 0.0 &&
                (!top_gpu_proc || cp.gpu_percent > top_gpu_proc->gpu_percent)) {
                top_gpu_proc = &cp;
            }
            const double score = estimate_power_score(cp.cpu_percent, cp.gpu_percent, cp.disk_total_bytes_per_sec);
            if (!top_power_proc || score > top_power_score) {
                top_power_proc = &cp;
                top_power_score = score;
            }
        }
        g.gpu_engine = top_gpu_proc ? top_gpu_proc->gpu_engine : std::string();
        g.power_usage_trend = top_power_proc ? top_power_proc->power_usage_trend : PowerUsageTrend::Stable;
    }

    return groups;
}

} // namespace ktm
