#include "ktm/process_collector.hpp"
#include "ktm/i18n.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <unordered_set>

#include <Windows.h>
#include <Psapi.h>
#include <appmodel.h>
#include <dwmapi.h>
#include <shlwapi.h>
#include <winternl.h>

namespace ktm {

namespace {

constexpr LONG kStatusInfoLengthMismatch = static_cast<LONG>(0xC0000004L);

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

std::unordered_map<uint32_t, std::vector<WindowInfo>> enumerate_visible_windows() {
    std::unordered_map<uint32_t, std::vector<WindowInfo>> by_pid;
    struct EnumCtx {
        std::unordered_map<uint32_t, std::vector<WindowInfo>>* map;
    } ctx{&by_pid};

    ::EnumWindows(
        [](HWND hwnd, LPARAM lparam) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lparam);
            if (!::IsWindowVisible(hwnd)) {
                return TRUE;
            }
            if (::GetWindow(hwnd, GW_OWNER) != nullptr) {
                return TRUE;
            }
            LONG_PTR ex_style = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if ((ex_style & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0) {
                return TRUE;
            }
            // Skip DWM-cloaked UWP/virtual-desktop windows (suspended Settings, CrossDevice, etc.)
            BOOL cloaked = FALSE;
            if (SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != FALSE) {
                return TRUE;
            }
            RECT rc{};
            if (!::GetWindowRect(hwnd, &rc) || (rc.right - rc.left) <= 0 || (rc.bottom - rc.top) <= 0) {
                return TRUE;
            }
            wchar_t cls_buf[128]{};
            int cls_len = ::GetClassNameW(hwnd, cls_buf, 128);
            std::wstring_view cls(cls_buf, static_cast<size_t>(std::max(0, cls_len)));
            if (cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd" ||
                cls == L"Shell_SecondaryTrayWnd" || cls == L"DummyDWMListenerWindow" ||
                cls == L"EdgeUiInputWndClass" || cls == L"Windows.UI.Core.CoreWindow" ||
                cls == L"IME" || cls == L"MSCTFIME UI") {
                return TRUE;
            }

            wchar_t title_buf[256]{};
            int title_len = ::GetWindowTextW(hwnd, title_buf, 256);
            if (title_len <= 0) {
                return TRUE;
            }
            DWORD pid = 0;
            ::GetWindowThreadProcessId(hwnd, &pid);
            if (pid == 0) {
                return TRUE;
            }

            // Unwrap ApplicationFrameWindow: attribute UWP window to hosted CoreWindow child PID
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
                    return TRUE;
                }
                pid = cs.target_pid;
            }

            WindowInfo wi;
            wi.hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
            wi.title = win::wide_to_utf8(title_buf, title_len);
            wi.is_responding = (::IsHungAppWindow(hwnd) == FALSE);
            (*c->map)[pid].push_back(std::move(wi));
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return by_pid;
}

std::string resolve_uwp_display_name(const std::string& package_full_name) {
    if (package_full_name.empty()) return {};
    static std::unordered_map<std::string, std::string> cache;
    if (auto it = cache.find(package_full_name); it != cache.end()) {
        return it->second;
    }
    std::string out;
    std::wstring key_path =
        L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages\\" +
        win::utf8_to_wide(package_full_name);
    win::UniqueRegKey pkg_key;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, key_path.c_str(), 0, KEY_READ, pkg_key.put()) == ERROR_SUCCESS) {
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
    cache.emplace(package_full_name, out);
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

    // User SID -> DOMAIN\Name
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

bool is_windows_system_process(const ProcessInfo& p) {
    if (p.pid == 0 || p.pid == 4) {
        return true;
    }
    std::string lower_name = win::to_lower_ascii(p.name);
    static const std::unordered_set<std::string> kWinProcs = {
        "registry", "smss.exe", "csrss.exe", "wininit.exe", "services.exe",
        "lsass.exe", "winlogon.exe", "dwm.exe", "fontdrvhost.exe", "svchost.exe",
        "conhost.exe", "openconsole.exe", "sihost.exe", "taskhostw.exe", "ctfmon.exe",
        "runtimebroker.exe", "shellexperiencehost.exe", "startmenuexperiencehost.exe",
        "searchhost.exe", "searchindexer.exe", "explorer.exe", "applicationframehost.exe",
        "audiodg.exe", "spoolsv.exe", "dllhost.exe", "wmiprvse.exe",
        "aggregatorhost.exe", "securityhealthservice.exe", "securityhealthsystray.exe",
        "memory compression", "secure system", "system"
    };
    if (kWinProcs.count(lower_name) > 0) {
        return true;
    }
    if (!p.image_path.empty()) {
        std::string lower_path = win::to_lower_ascii(p.image_path);
        if (lower_path.find("\\windows\\system32\\") != std::string::npos ||
            lower_path.find("\\windows\\syswow64\\") != std::string::npos) {
            if (!p.has_visible_window) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

ProcessCollector::ProcessCollector() {
    SYSTEM_INFO si{};
    ::GetNativeSystemInfo(&si);
    logical_processors_ = (si.dwNumberOfProcessors > 0) ? si.dwNumberOfProcessors : 1;
    sys_info_buf_.resize(512 * 1024);
}

ProcessCollector::~ProcessCollector() = default;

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

PowerUsageLevel ProcessCollector::estimate_power_usage(
    double cpu_percent,
    double gpu_percent,
    double disk_bytes_per_sec) noexcept {
    const double disk_mb_s = disk_bytes_per_sec / (1024.0 * 1024.0);
    const double score = cpu_percent * 1.0 + gpu_percent * 0.8 + disk_mb_s * 0.15;
    if (score >= 25.0) return PowerUsageLevel::VeryHigh;
    if (score >= 12.0) return PowerUsageLevel::High;
    if (score >= 4.0)  return PowerUsageLevel::Moderate;
    if (score >= 0.8)  return PowerUsageLevel::Low;
    return PowerUsageLevel::VeryLow;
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
            std::size_t next_sz = (ret_len > sys_info_buf_.size())
                                      ? (static_cast<std::size_t>(ret_len) + 128 * 1024)
                                      : (sys_info_buf_.size() * 2);
            sys_info_buf_.resize(next_sz);
        } else {
            break;
        }
    }
    if (status < 0) {
        return;
    }

    const uint64_t now_100ns = win::now_filetime_100ns();
    const uint64_t delta_wall_100ns = (last_sample_time_100ns_ > 0 && now_100ns > last_sample_time_100ns_)
                                          ? (now_100ns - last_sample_time_100ns_)
                                          : 0;
    const double delta_sec = static_cast<double>(delta_wall_100ns) / 1e7;

    auto visible_windows = enumerate_visible_windows();
    std::unordered_map<ProcessKey, PrevProcessSample, ProcessKeyHash> next_samples;
    next_samples.reserve(prev_samples_.size() + 32);
    std::unordered_set<ProcessKey, ProcessKeyHash> alive_keys;
    alive_keys.reserve(prev_samples_.size() + 32);

    std::size_t offset = 0;
    while (offset < sys_info_buf_.size()) {
        const auto* spi = reinterpret_cast<const KtmSystemProcessInfo*>(sys_info_buf_.data() + offset);

        ProcessInfo info;
        info.pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spi->UniqueProcessId));
        info.parent_pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spi->InheritedFromUniqueProcessId));
        info.session_id = spi->SessionId;
        info.create_time_100ns = static_cast<uint64_t>(spi->CreateTime.QuadPart);

        if (info.pid == 0) {
            info.name = "System Idle Process";
            info.display_name = "System Idle Process";
            info.user_name = "SYSTEM";
            info.integrity = IntegrityLevel::System;
            info.is_critical_system = true;
        } else if (spi->ImageName.Buffer && spi->ImageName.Length > 0) {
            info.name = win::wide_to_utf8(spi->ImageName.Buffer,
                                          static_cast<int>(spi->ImageName.Length / sizeof(wchar_t)));
        } else if (info.pid == 4) {
            info.name = "System";
            info.display_name = "System";
            info.user_name = "SYSTEM";
            info.integrity = IntegrityLevel::System;
            info.is_critical_system = true;
        } else {
            info.name = "Unknown";
        }

        info.thread_count = spi->NumberOfThreads;
        info.handle_count = spi->HandleCount;
        info.base_priority = spi->BasePriority;
        info.cycle_time = spi->CycleTime;
        info.page_fault_count = spi->PageFaultCount;
        info.virtual_size_bytes = static_cast<uint64_t>(spi->VirtualSize);

        info.working_set_bytes = static_cast<uint64_t>(spi->WorkingSetSize);
        info.private_working_set_bytes = (spi->WorkingSetPrivateSize.QuadPart > 0)
                                             ? static_cast<uint64_t>(spi->WorkingSetPrivateSize.QuadPart)
                                             : static_cast<uint64_t>(spi->PrivatePageCount);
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

        // Check if all threads are suspended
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

        ProcessKey key{info.pid, info.create_time_100ns};
        alive_keys.insert(key);

        if (delta_wall_100ns > 0) {
            auto prev_it = prev_samples_.find(key);
            if (prev_it != prev_samples_.end()) {
                const uint64_t d_cpu = (info.cpu_time_100ns >= prev_it->second.cpu_time_100ns)
                                           ? (info.cpu_time_100ns - prev_it->second.cpu_time_100ns)
                                           : 0;
                info.cpu_percent = compute_cpu_percent(d_cpu, delta_wall_100ns, logical_processors_);

                if (delta_sec > 0.0) {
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
        }
        next_samples[key] = PrevProcessSample{info.cpu_time_100ns, info.io_read_bytes, info.io_write_bytes};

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
                    info.is_efficiency_mode =
                        ((throttle.ControlMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0) &&
                        ((throttle.StateMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0);
                }

                auto cache_it = static_cache_.find(key);
                if (cache_it == static_cache_.end()) {
                    if (fast_initial) {
                        // Ultra-fast Tick 1 path: grab image path only (no disk GetFileVersionInfoW,
                        // no token/command-line/package queries) so first frame renders in < 20ms.
                        wchar_t path_buf[1024]{};
                        DWORD path_len = 1024;
                        if (::QueryFullProcessImageNameW(hproc.get(), 0, path_buf, &path_len) && path_len > 0) {
                            info.image_path = win::wide_to_utf8(path_buf, static_cast<int>(path_len));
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
                                cvi.display_name = !ver.file_description.empty() ? ver.file_description : info.name;
                                cvi.publisher = ver.company_name;
                                vit = version_cache_.emplace(std::move(lower_path), std::move(cvi)).first;
                            }
                            sc.display_name = vit->second.display_name;
                            sc.publisher = vit->second.publisher;
                        } else {
                            sc.display_name = info.name;
                        }

                        sc.command_line = query_command_line(hproc.get());
                        query_token_info(hproc.get(), sc.user_name, sc.is_elevated, sc.is_uac_virtualized, sc.integrity);

                        PROCESS_MITIGATION_DEP_POLICY dep{};
                        if (::GetProcessMitigationPolicy(hproc.get(), ProcessDEPPolicy, &dep, sizeof(dep))) {
                            sc.dep_enabled = (dep.Enable != 0);
                        }

                        USHORT proc_machine = IMAGE_FILE_MACHINE_UNKNOWN;
                        USHORT native_machine = IMAGE_FILE_MACHINE_UNKNOWN;
                        if (::IsWow64Process2(hproc.get(), &proc_machine, &native_machine)) {
                            USHORT effective = (proc_machine != IMAGE_FILE_MACHINE_UNKNOWN) ? proc_machine : native_machine;
                            if (effective == IMAGE_FILE_MACHINE_I386) {
                                sc.arch = ProcessArchitecture::X86;
                            } else if (effective == IMAGE_FILE_MACHINE_AMD64) {
                                sc.arch = ProcessArchitecture::X64;
                            } else if (effective == IMAGE_FILE_MACHINE_ARM64) {
                                sc.arch = ProcessArchitecture::Arm64;
                            }
                        }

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
                                    sc.is_immersive = !sc.package_full_name.empty();
                                    std::string uwp_name = resolve_uwp_display_name(sc.package_full_name);
                                    if (!uwp_name.empty()) {
                                        sc.display_name = std::move(uwp_name);
                                    }
                                }
                            }
                        }

                        if (sc.arch == ProcessArchitecture::X86 && is_64bit_windows() && !sc.display_name.empty()) {
                            const std::string tag = KTMT("(32-bit)");
                            if (sc.display_name.find(tag) == std::string::npos) {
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
                    info.arch = sc.arch;
                    info.integrity = sc.integrity;
                    info.is_elevated = sc.is_elevated;
                    info.is_uac_virtualized = sc.is_uac_virtualized;
                    info.is_immersive = sc.is_immersive;
                    info.dep_enabled = sc.dep_enabled;
                }
            }
        }

        if (info.display_name.empty()) {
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

        auto win_it = visible_windows.find(info.pid);
        if (win_it != visible_windows.end() && !win_it->second.empty()) {
            info.has_visible_window = true;
            info.windows = std::move(win_it->second);
            for (const auto& w : info.windows) {
                if (!w.is_responding) {
                    info.status = ProcessStatus::NotResponding;
                    break;
                }
            }
        }

        if (info.has_visible_window && info.pid > 4) {
            info.category = ProcessCategory::App;
        } else if (is_windows_system_process(info)) {
            info.category = ProcessCategory::Windows;
        } else {
            info.category = ProcessCategory::Background;
        }

        info.power_usage = estimate_power_usage(info.cpu_percent, info.gpu_percent, info.disk_total_bytes_per_sec);

        out_processes.push_back(std::move(info));

        if (spi->NextEntryOffset == 0) {
            break;
        }
        offset += spi->NextEntryOffset;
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
}

std::vector<ProcessGroup> ProcessCollector::build_process_groups(const std::vector<ProcessInfo>& processes) {
    std::vector<ProcessGroup> groups;
    std::unordered_map<uint32_t, std::size_t> pid_to_proc_idx;
    pid_to_proc_idx.reserve(processes.size());
    for (std::size_t i = 0; i < processes.size(); ++i) {
        pid_to_proc_idx.emplace(processes[i].pid, i);
    }

    auto never_tree_merge = [](const std::string& lower_name) noexcept {
        return lower_name == "svchost.exe" || lower_name == "conhost.exe" ||
               lower_name == "dllhost.exe" || lower_name == "runtimebroker.exe" ||
               lower_name == "backgroundtaskhost.exe" || lower_name == "explorer.exe";
    };

    auto find_group_root_pid = [&](const ProcessInfo& start) -> uint32_t {
        uint32_t cur_pid = start.pid;
        std::string base_lower = win::to_lower_ascii(start.name);
        if (never_tree_merge(base_lower)) {
            return cur_pid;
        }
        const ProcessInfo* cur = &start;
        for (int depth = 0; depth < 16 && cur->parent_pid > 4 && cur->parent_pid != cur_pid; ++depth) {
            auto pit = pid_to_proc_idx.find(cur->parent_pid);
            if (pit == pid_to_proc_idx.end()) break;
            const auto& parent = processes[pit->second];
            if (win::to_lower_ascii(parent.name) != base_lower) {
                break;
            }
            cur_pid = parent.pid;
            cur = &parent;
        }
        return cur_pid;
    };

    std::unordered_map<std::string, std::size_t> key_to_idx;
    key_to_idx.reserve(processes.size());

    for (const auto& p : processes) {
        if (p.pid == 0) {
            continue;
        }

        const uint32_t root_pid = find_group_root_pid(p);
        std::string base_key = !p.package_full_name.empty()
                                   ? (win::to_lower_ascii(p.package_full_name) + "#" + std::to_string(root_pid))
                                   : ("tree:" + std::to_string(root_pid));
        auto it = key_to_idx.find(base_key);
        if (it == key_to_idx.end()) {
            ProcessGroup g;
            g.group_key = base_key;
            g.name = !p.display_name.empty() ? p.display_name : p.name;
            g.primary_image_path = p.image_path;
            g.category = p.category;
            g.primary_pid = p.pid;
            g.cpu_percent = p.cpu_percent;
            g.memory_bytes = p.private_working_set_bytes;
            g.disk_bytes_per_sec = p.disk_total_bytes_per_sec;
            g.network_bytes_per_sec = p.network_bytes_per_sec;
            g.gpu_percent = p.gpu_percent;
            g.any_suspended = (p.status == ProcessStatus::Suspended);
            g.any_not_responding = (p.status == ProcessStatus::NotResponding);
            g.any_efficiency_mode = p.is_efficiency_mode;
            g.child_pids.push_back(p.pid);

            key_to_idx.emplace(std::move(base_key), groups.size());
            groups.push_back(std::move(g));
        } else {
            auto& g = groups[it->second];
            if (p.category == ProcessCategory::App) {
                g.category = ProcessCategory::App;
                g.primary_pid = p.pid;
                if (!p.image_path.empty()) {
                    g.primary_image_path = p.image_path;
                }
            }
            g.cpu_percent += p.cpu_percent;
            g.memory_bytes += p.private_working_set_bytes;
            g.disk_bytes_per_sec += p.disk_total_bytes_per_sec;
            g.network_bytes_per_sec += p.network_bytes_per_sec;
            g.gpu_percent += p.gpu_percent;
            g.any_suspended = g.any_suspended || (p.status == ProcessStatus::Suspended);
            g.any_not_responding = g.any_not_responding || (p.status == ProcessStatus::NotResponding);
            g.any_efficiency_mode = g.any_efficiency_mode || p.is_efficiency_mode;
            g.child_pids.push_back(p.pid);
        }
    }

    for (auto& g : groups) {
        if (g.cpu_percent > 100.0) g.cpu_percent = 100.0;
        if (g.gpu_percent > 100.0) g.gpu_percent = 100.0;
        g.power_usage = estimate_power_usage(g.cpu_percent, g.gpu_percent, g.disk_bytes_per_sec);
    }

    return groups;
}

} // namespace ktm
