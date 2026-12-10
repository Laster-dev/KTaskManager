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
#include <propkey.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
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

    using GhostFromHungFn = HWND(WINAPI*)(HWND);
    static GhostFromHungFn ghost_from_hung = []() -> GhostFromHungFn {
        HMODULE h = ::GetModuleHandleW(L"user32.dll");
        return h ? reinterpret_cast<GhostFromHungFn>(::GetProcAddress(h, "GhostWindowFromHungWindow")) : nullptr;
    }();
    static GhostFromHungFn hung_from_ghost = []() -> GhostFromHungFn {
        HMODULE h = ::GetModuleHandleW(L"user32.dll");
        return h ? reinterpret_cast<GhostFromHungFn>(::GetProcAddress(h, "HungWindowFromGhostWindow")) : nullptr;
    }();

    ::EnumWindows(
        [](HWND hwnd, LPARAM lparam) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lparam);
            if (!::IsWindowVisible(hwnd)) {
                return TRUE;
            }
            // Matches Taskmgr.exe ShouldIncludeDesktopWindow:
            // Skip only when owner exists AND is visible; allow WS_EX_APPWINDOW (0x40000) override.
            HWND owner = ::GetWindow(hwnd, GW_OWNER);
            if (owner != nullptr && ::IsWindowVisible(owner)) {
                return TRUE;
            }
            LONG_PTR ex_style = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if ((ex_style & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0 &&
                (ex_style & WS_EX_APPWINDOW) == 0) {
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
            int cls_len = ::GetClassNameW(hwnd, cls_buf, 128);
            std::wstring_view cls(cls_buf, static_cast<size_t>(std::max(0, cls_len)));
            if (cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd" ||
                cls == L"Shell_SecondaryTrayWnd" || cls == L"DummyDWMListenerWindow" ||
                cls == L"EdgeUiInputWndClass" || cls == L"Windows.UI.Core.CoreWindow" ||
                cls == L"IME" || cls == L"MSCTFIME UI") {
                return TRUE;
            }
            // Skip DWM-cloaked non-UWP/background windows, but keep ApplicationFrameWindow so
            // suspended UWP apps (e.g., Windows Settings) stay in Apps just like native Task Manager!
            if (cls != L"ApplicationFrameWindow") {
                BOOL cloaked = FALSE;
                if (SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != FALSE) {
                    return TRUE;
                }
            }
            RECT rc{};
            if (!::GetWindowRect(hwnd, &rc) || (rc.right - rc.left) <= 0 || (rc.bottom - rc.top) <= 0) {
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

std::string resolve_aumid_display_name(HANDLE hproc, std::string& out_aumid) {
    out_aumid.clear();
    using GetAumidFn = LONG(WINAPI*)(HANDLE, UINT32*, PWSTR);
    static GetAumidFn fn = []() -> GetAumidFn {
        HMODULE h = ::GetModuleHandleW(L"kernel32.dll");
        return h ? reinterpret_cast<GetAumidFn>(::GetProcAddress(h, "GetApplicationUserModelId")) : nullptr;
    }();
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
    while (!aumid.empty() && aumid.back() == L'\0') aumid.pop_back();
    if (aumid.empty()) {
        return {};
    }
    out_aumid = win::wide_to_utf8(aumid);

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
            // Matches Taskmgr.exe GetFriendlyNameFromImmersivePropertyStore (0x14004b8a0):
            // 1. PKEY_Tile_LongDisplayName ({86D40B4D-9069-443C-B39A-2A53B40DC475}, 11)
            // 2. Fallback to PKEY_ItemNameDisplay / DEVPKEY_NAME ({B725F130-47EF-101A-A5F1-02608C9EEBAC}, 10)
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

std::string extract_package_family_name(const std::string& package_full_name) {
    if (package_full_name.empty()) {
        return {};
    }
    // PackageFullName format: <Name>_<Version>_<Arch>_<ResourceId>_<PublisherId>
    // PackageFamilyName format: <Name>_<PublisherId>
    const std::size_t first_us = package_full_name.find('_');
    const std::size_t last_us = package_full_name.rfind('_');
    if (first_us != std::string::npos && last_us != std::string::npos && last_us > first_us) {
        return win::to_lower_ascii(package_full_name.substr(0, first_us) + package_full_name.substr(last_us));
    }
    return win::to_lower_ascii(package_full_name);
}

std::string resolve_uwp_display_name(const std::string& package_full_name) {
    if (package_full_name.empty()) return {};
    static std::unordered_map<std::string, std::string> cache;
    if (auto it = cache.find(package_full_name); it != cache.end()) {
        return it->second;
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

using GetPackagePathByFullNameFn = LONG(WINAPI*)(PCWSTR, UINT32*, PWSTR);

GetPackagePathByFullNameFn get_package_path_by_full_name_fn() noexcept {
    static auto fn = reinterpret_cast<GetPackagePathByFullNameFn>(
        ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "GetPackagePathByFullName"));
    return fn;
}

// Query AppxManifest.xml once per (package_full_name, exe_name) pair (cached) to match Windows Task Manager:
// user-facing UWP apps declare an <Application Executable="...<exe>"> whose opening <VisualElements>
// does NOT set AppListEntry="none", whereas shell/background hosts set AppListEntry="none".
bool is_user_facing_uwp_app(const std::string& package_full_name, const std::string& exe_name) {
    if (package_full_name.empty() || exe_name.empty()) return false;
    const std::string lower_exe = win::to_lower_ascii(exe_name);
    const std::string cache_key = package_full_name + "|" + lower_exe;
    static std::unordered_map<std::string, bool> s_pkg_cache;
    if (auto it = s_pkg_cache.find(cache_key); it != s_pkg_cache.end()) {
        return it->second;
    }

    bool user_facing = false;
    auto fn = get_package_path_by_full_name_fn();
    if (fn) {
        std::wstring wfull = win::utf8_to_wide(package_full_name);
        UINT32 len = 0;
        if (fn(wfull.c_str(), &len, nullptr) == ERROR_INSUFFICIENT_BUFFER && len > 1 && len < 4096) {
            std::wstring path(len, L'\0');
            if (fn(wfull.c_str(), &len, path.data()) == ERROR_SUCCESS) {
                while (!path.empty() && path.back() == L'\0') path.pop_back();
                if (!path.empty()) {
                    std::wstring manifest_path = path + L"\\AppxManifest.xml";
                    win::UniqueHandle h(::CreateFileW(
                        manifest_path.c_str(), GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
                    if (h) {
                        LARGE_INTEGER fsz{};
                        if (::GetFileSizeEx(h.get(), &fsz) && fsz.QuadPart > 0 && fsz.QuadPart <= 512 * 1024) {
                            std::string xml(static_cast<size_t>(fsz.QuadPart), '\0');
                            DWORD read_bytes = 0;
                            if (::ReadFile(h.get(), xml.data(), static_cast<DWORD>(xml.size()), &read_bytes, nullptr)) {
                                xml.resize(read_bytes);
                                std::string low = win::to_lower_ascii(xml);
                                // Scan each <application ...> ... </application> block matching this process's executable
                                size_t pos = 0;
                                while ((pos = low.find("<application", pos)) != std::string::npos) {
                                    const char next_ch = (pos + 12 < low.size()) ? low[pos + 12] : '\0';
                                    if (next_ch != ' ' && next_ch != '\t' && next_ch != '\r' && next_ch != '\n' && next_ch != '>') {
                                        pos += 12;
                                        continue;
                                    }
                                    const size_t open_end = low.find('>', pos);
                                    const size_t app_end = low.find("</application>", pos);
                                    if (open_end == std::string::npos || app_end == std::string::npos || app_end < open_end) {
                                        break;
                                    }
                                    std::string_view open_tag(low.data() + pos, open_end - pos);
                                    bool exe_matches = false;
                                    size_t ep = open_tag.find("executable=\"");
                                    if (ep != std::string_view::npos) {
                                        ep += 12;
                                        const size_t eq = open_tag.find('"', ep);
                                        if (eq != std::string_view::npos) {
                                            std::string_view exec_val = open_tag.substr(ep, eq - ep);
                                            const size_t slash = exec_val.find_last_of("\\/");
                                            std::string_view base = (slash != std::string_view::npos) ? exec_val.substr(slash + 1) : exec_val;
                                            if (base == lower_exe) {
                                                exe_matches = true;
                                            }
                                        }
                                    }
                                    if (exe_matches) {
                                        std::string_view body(low.data() + open_end, app_end - open_end);
                                        size_t vpos = 0;
                                        while ((vpos = body.find("visualelements", vpos)) != std::string_view::npos) {
                                            // Verify it is an OPENING tag (<visualelements or <uap:visualelements), NOT </uap:visualelements>!
                                            const size_t lt = body.rfind('<', vpos);
                                            if (lt != std::string_view::npos && lt + 1 < body.size() && body[lt + 1] != '/') {
                                                const size_t gt = body.find('>', vpos);
                                                if (gt != std::string_view::npos) {
                                                    std::string_view vtag = body.substr(lt, gt - lt);
                                                    const bool is_none = (vtag.find("applistentry=\"none\"") != std::string_view::npos) ||
                                                                         (vtag.find("applistentry='none'") != std::string_view::npos);
                                                    if (!is_none) {
                                                        user_facing = true;
                                                        break;
                                                    }
                                                }
                                            }
                                            vpos += 14;
                                        }
                                    }
                                    if (user_facing) break;
                                    pos = app_end + 14;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    s_pkg_cache.emplace(cache_key, user_facing);
    return user_facing;
}

bool is_suspended_interactive_uwp_app(const ProcessInfo& p) {
    if (!p.is_immersive || p.package_full_name.empty() || p.status != ProcessStatus::Suspended) {
        return false;
    }
    return is_user_facing_uwp_app(p.package_full_name, p.name);
}

std::string resolve_start_menu_app_name(const std::string& image_path) {
    if (image_path.empty()) {
        return {};
    }
    const std::string key = win::to_lower_ascii(image_path);
    if (key.find("\\windows\\") != std::string::npos) {
        return {};
    }

    static std::once_flag s_once;
    static std::unordered_map<std::string, std::string> s_map;
    std::call_once(s_once, []() {
        const HRESULT hr_co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const bool need_uninit = SUCCEEDED(hr_co);

        IShellLinkW* psl = nullptr;
        IPersistFile* ppf = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                         IID_IShellLinkW, reinterpret_cast<void**>(&psl))) &&
            psl &&
            SUCCEEDED(psl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&ppf))) &&
            ppf) {
            auto scan_dir = [&](auto&& self, const std::wstring& dir, int depth) -> void {
                if (depth > 4) return;
                WIN32_FIND_DATAW fd{};
                HANDLE h = ::FindFirstFileW((dir + L"\\*").c_str(), &fd);
                if (h == INVALID_HANDLE_VALUE) return;
                do {
                    if (fd.cFileName[0] == L'.' &&
                        (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
                        continue;
                    }
                    const std::wstring full = dir + L"\\" + fd.cFileName;
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                        self(self, full, depth + 1);
                    } else {
                        const std::wstring fname = fd.cFileName;
                        if (fname.size() > 4 &&
                            _wcsicmp(fname.c_str() + fname.size() - 4, L".lnk") == 0) {
                            if (SUCCEEDED(ppf->Load(full.c_str(), STGM_READ))) {
                                wchar_t args[128]{};
                                if (SUCCEEDED(psl->GetArguments(args, static_cast<int>(_countof(args)))) &&
                                    args[0] != L'\0') {
                                    continue;
                                }
                                wchar_t raw_target[MAX_PATH]{};
                                if (SUCCEEDED(psl->GetPath(raw_target, MAX_PATH, nullptr, SLGP_RAWPATH)) &&
                                    raw_target[0] != L'\0') {
                                    wchar_t expanded[MAX_PATH]{};
                                    const DWORD n = ::ExpandEnvironmentStringsW(raw_target, expanded, MAX_PATH);
                                    const wchar_t* target_w = (n > 0 && n < MAX_PATH) ? expanded : raw_target;
                                    std::string target = win::to_lower_ascii(win::wide_to_utf8(target_w));
                                    if (target.size() > 4 &&
                                        target.compare(target.size() - 4, 4, ".exe") == 0 &&
                                        target.find("\\windows\\") == std::string::npos) {
                                        std::string disp;
                                        SHFILEINFOW sfi{};
                                        if (::SHGetFileInfoW(full.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) &&
                                            sfi.szDisplayName[0] != L'\0') {
                                            disp = win::wide_to_utf8(sfi.szDisplayName);
                                        } else {
                                            disp = win::wide_to_utf8(fname.substr(0, fname.size() - 4));
                                        }
                                        // Strip trailing ".lnk" if SHGetFileInfo kept it
                                        if (disp.size() > 4 &&
                                            win::to_lower_ascii(disp.substr(disp.size() - 4)) == ".lnk") {
                                            disp.resize(disp.size() - 4);
                                        }
                                        const std::string disp_low = win::to_lower_ascii(disp);
                                        if (disp.empty() ||
                                            disp_low.find("uninstall") != std::string::npos ||
                                            disp.find("卸载") != std::string::npos) {
                                            continue;
                                        }
                                        auto it = s_map.find(target);
                                        if (it == s_map.end() || disp.size() < it->second.size()) {
                                            s_map[std::move(target)] = std::move(disp);
                                        }
                                    }
                                }
                            }
                        }
                    }
                } while (::FindNextFileW(h, &fd));
                ::FindClose(h);
            };

            const KNOWNFOLDERID folders[] = {FOLDERID_CommonPrograms, FOLDERID_Programs};
            for (const auto& fid : folders) {
                PWSTR path = nullptr;
                if (SUCCEEDED(::SHGetKnownFolderPath(fid, 0, nullptr, &path)) && path) {
                    scan_dir(scan_dir, path, 0);
                    ::CoTaskMemFree(path);
                }
            }
        }
        if (ppf) ppf->Release();
        if (psl) psl->Release();
        if (need_uninit) ::CoUninitialize();
    });

    auto it = s_map.find(key);
    return (it != s_map.end()) ? it->second : std::string{};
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

bool is_dwm_or_umfd_account(const std::string& user_name) noexcept {
    if (user_name.empty()) {
        return false;
    }
    const std::string low = win::to_lower_ascii(user_name);
    return low.rfind("window manager\\dwm-", 0) == 0 ||
           low.rfind("font driver host\\umfd-", 0) == 0;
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

bool is_background_broker_path(const std::string& image_path) {
    if (image_path.empty()) {
        return false;
    }
    static const std::unordered_set<std::string> kPaths = []() {
        const wchar_t* raw[] = {
            L"%windir%\\system32\\backgroundTaskHost.exe",
            L"%windir%\\system32\\backgroundTransferHost.exe",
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

bool is_explorer_path(const std::string& image_path) {
    if (image_path.empty()) {
        return false;
    }
    static const std::string kExplorer = expand_env_path_lower(L"%windir%\\explorer.exe");
    return !kExplorer.empty() && win::to_lower_ascii(image_path) == kExplorer;
}

bool query_process_break_on_termination(uint32_t pid) noexcept {
    auto fn = get_nt_query_proc_info();
    if (!fn || pid <= 4) {
        return false;
    }
    // Matches Taskmgr.exe IsCriticalProcess (0x140091363):
    // ProcessBreakOnTermination (29) requires PROCESS_QUERY_INFORMATION (0x0400),
    // NOT PROCESS_QUERY_LIMITED_INFORMATION (which returns STATUS_ACCESS_DENIED).
    win::UniqueHandle hproc(::OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid));
    if (!hproc) {
        return false;
    }
    constexpr ULONG kProcessBreakOnTermination = 29;
    ULONG break_val = 0;
    ULONG ret_len = 0;
    const NTSTATUS st = fn(hproc.get(), kProcessBreakOnTermination, &break_val, sizeof(break_val), &ret_len);
    return (st >= 0) && (break_val != 0);
}

std::string resolve_window_relaunch_display_name(uint64_t hwnd_val) {
    HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(hwnd_val));
    if (!hwnd || !::IsWindow(hwnd)) {
        return {};
    }
    IPropertyStore* pstore = nullptr;
    if (FAILED(::SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&pstore))) || !pstore) {
        return {};
    }
    // PKEY_AppUserModel_RelaunchDisplayNameResource: {9F4C2855-9F79-4B39-A8D0-E1D42DE1D5F3}, 4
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

bool is_windows_system_process(
    const ProcessInfo& p,
    const std::unordered_set<uint32_t>& share_service_pids,
    uint32_t scm_pid) {
    if (p.pid == 0 || p.pid == 4 || (scm_pid > 4 && p.pid == scm_pid)) {
        return true;
    }
    // Matches Taskmgr.exe SetProcessItemGroup branch A (flags_4C8 bit4 = IsExplorerPath):
    // Explorer with 0 visible windows -> Windows processes.
    if (is_explorer_path(p.image_path) && !p.has_visible_window) {
        return true;
    }
    // BackgroundBrokerProcessPaths (backgroundTaskHost / backgroundTransferHost) -> always Background.
    if (is_background_broker_path(p.image_path)) {
        return false;
    }
    // Kernel virtual processes (no disk image and not an .exe file, e.g., Registry / Memory Compression / Secure System).
    if (p.image_path.empty() && !p.has_visible_window) {
        const std::string low_name = win::to_lower_ascii(p.name);
        if (low_name.size() < 4 || low_name.compare(low_name.size() - 4, 4, ".exe") != 0) {
            return true;
        }
    }
    // Taskmgr.exe IsCriticalProcessPath (14 official paths) -> Windows processes.
    if (is_critical_process_path(p.image_path)) {
        return true;
    }
    // Packaged / UWP hosts (Immersive flag 0x100000) are excluded from critical check.
    if (p.is_immersive || !p.package_full_name.empty()) {
        return false;
    }
    // NtQueryInformationProcess(ProcessBreakOnTermination = 29) -> Windows processes.
    if (p.is_critical_system) {
        return true;
    }
    // Non-elevated fallback when OpenProcess cannot read image_path of Session 0 svchost.exe:
    if (p.image_path.empty() && !p.has_visible_window && share_service_pids.count(p.pid) > 0) {
        return true;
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

        // Matches Taskmgr.exe UpdateProcess (0x140023d40 & 0x140023eb8):
        // Read SYSTEM_PROCESS_INFORMATION_EXTENSION.Flags.Classification (bits 1..4) right after Threads[].
        // 1=System, 2=SecureSystem, 3=MemCompression (skipped before CreateEntry), 4=Registry.
        uint32_t kernel_classification = 0;
        {
            const std::size_t entry_size = (spi->NextEntryOffset != 0)
                                               ? static_cast<std::size_t>(spi->NextEntryOffset)
                                               : (sys_info_buf_.size() - offset);
            const std::size_t ext_off = sizeof(KtmSystemProcessInfo) +
                                        static_cast<std::size_t>(spi->NumberOfThreads) * sizeof(KtmSystemThreadInfo);
            if (ext_off + 0x34 <= entry_size && offset + ext_off + 0x34 <= sys_info_buf_.size()) {
                uint32_t ext_flags = 0;
                std::memcpy(&ext_flags, reinterpret_cast<const uint8_t*>(spi) + ext_off + 0x30, sizeof(ext_flags));
                kernel_classification = (ext_flags >> 1) & 0xFu;
            }
        }
        if (kernel_classification == 3) {
            if (spi->NextEntryOffset == 0) {
                break;
            }
            offset += spi->NextEntryOffset;
            continue;
        }

        ProcessInfo info;
        info.pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spi->UniqueProcessId));
        info.parent_pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spi->InheritedFromUniqueProcessId));
        info.session_id = spi->SessionId;
        info.create_time_100ns = static_cast<uint64_t>(spi->CreateTime.QuadPart);
        if (kernel_classification >= 1 && kernel_classification <= 4) {
            info.is_critical_system = true;
        }

        if (info.pid == 0) {
            info.name = "System Idle Process";
            info.display_name = "System Idle Process";
            info.user_name = "SYSTEM";
            info.integrity = IntegrityLevel::System;
            info.is_critical_system = true;
        } else if (info.pid == 4) {
            info.name = "System";
            // Matches Taskmgr.exe UpdateProcess (0x140023e13): PID 4 explicitly displays as "ntoskrnl.exe".
            info.display_name = "ntoskrnl.exe";
            info.user_name = "SYSTEM";
            info.integrity = IntegrityLevel::System;
            info.is_critical_system = true;
        } else if (spi->ImageName.Buffer && spi->ImageName.Length > 0) {
            info.name = win::wide_to_utf8(spi->ImageName.Buffer,
                                          static_cast<int>(spi->ImageName.Length / sizeof(wchar_t)));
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
                            info.is_windows_os_binary =
                                is_under_windows_dir_non_driverstore(win::to_lower_ascii(info.image_path));
                        }
                        if (!info.is_critical_system) {
                            info.is_critical_system = query_process_break_on_termination(info.pid);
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

                        sc.is_critical_system = info.is_critical_system;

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
                                    std::string uwp_name = resolve_aumid_display_name(hproc.get(), sc.aumid);
                                    if (uwp_name.empty()) {
                                        uwp_name = resolve_uwp_display_name(sc.package_full_name);
                                    }
                                    if (!uwp_name.empty()) {
                                        sc.display_name = std::move(uwp_name);
                                    }
                                }
                            }
                        }

                        if (!sc.is_critical_system && !sc.is_immersive && sc.package_full_name.empty()) {
                            sc.is_critical_system = query_process_break_on_termination(info.pid);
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
                    info.aumid = sc.aumid;
                    info.arch = sc.arch;
                    info.integrity = sc.integrity;
                    info.is_elevated = sc.is_elevated;
                    info.is_uac_virtualized = sc.is_uac_virtualized;
                    info.is_immersive = sc.is_immersive;
                    info.is_critical_system = sc.is_critical_system;
                    info.is_windows_os_binary = sc.is_windows_os_binary;
                    info.dep_enabled = sc.dep_enabled;
                }
            }
        }

        if (info.display_name.empty()) {
            // Matches Taskmgr.exe ProcessFriendlyNamePlatformDataSource fallback:
            // Kernel pseudo-processes (e.g. Registry, Secure System) have no user-mode image
            // and resolve their FileDescription from %SystemRoot%\System32\ntoskrnl.exe ("NT Kernel & System").
            if (info.pid > 4 && info.image_path.empty() && is_kernel_virtual_process_name(info.name)) {
                info.display_name = get_ntoskrnl_file_description();
            } else {
                info.display_name = info.name;
            }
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

        info.power_usage = estimate_power_usage(info.cpu_percent, info.gpu_percent, info.disk_total_bytes_per_sec);

        out_processes.push_back(std::move(info));

        if (spi->NextEntryOffset == 0) {
            break;
        }
        offset += spi->NextEntryOffset;
    }

    // Second pass: classify every process using pure OS attributes & SCM service info (zero hardcoded names).
    const auto scm_pids = fast_initial ? ScmServicePids{} : query_active_scm_pids();
    // Dynamically identify the Service Control Manager PID (the common parent of all active Windows services).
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
    for (auto& info : out_processes) {
        if ((info.has_visible_window || is_suspended_interactive_uwp_app(info)) && info.pid > 4) {
            info.category = ProcessCategory::App;
        } else if (is_windows_system_process(info, scm_pids.share_service_pids, scm_pid)) {
            info.category = ProcessCategory::Windows;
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
    append_system_pseudo_groups(out_groups);
}

void ProcessCollector::append_system_pseudo_groups(std::vector<ProcessGroup>& groups) {
    // Matches Taskmgr.exe IS_FAKE_PID / HasDisabledOperations (Feature 59416109 ON):
    // Synthesize "System Interrupts" (PID 1) and "Temporary Process" (PID -2 / 0xFFFFFFFE)
    // in the Windows processes group.
    {
        ProcessGroup sys_irq;
        sys_irq.group_key = "fake:1";
        sys_irq.name = KTMT("System Interrupts");
        sys_irq.category = ProcessCategory::Windows;
        sys_irq.primary_pid = 1;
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
    std::unordered_map<uint32_t, std::size_t> pid_to_proc_idx;
    pid_to_proc_idx.reserve(processes.size());
    for (std::size_t i = 0; i < processes.size(); ++i) {
        pid_to_proc_idx.emplace(processes[i].pid, i);
    }

    DWORD shell_pid = 0;
    if (HWND h_shell = ::GetShellWindow()) {
        ::GetWindowThreadProcessId(h_shell, &shell_pid);
    }

    // Pure OS-attribute grouping boundary (zero hardcoded process names):
    // 1. Kernel / critical / Windows processes and desktop Shell process (GetShellWindow).
    // 2. Protected / inaccessible processes (image_path empty) must never absorb child trees.
    // 3. OS shells/brokers (visible OS windows, Session 0 OS binaries, or OS binaries spawned by Session 0)
    //    do not absorb unrelated different-exe child processes; whereas user-spawned OS helpers like
    //    cmd.exe/conhost.exe inside an IDE or terminal pass through to their host app.
    auto is_system_boundary = [&](const ProcessInfo& proc) noexcept -> bool {
        if (proc.pid <= 4 ||
            proc.pid == shell_pid ||
            proc.category == ProcessCategory::Windows ||
            proc.is_critical_system ||
            is_non_aggregatable_path(proc.image_path) ||
            is_background_broker_path(proc.image_path)) {
            return true;
        }
        if (proc.is_windows_os_binary) {
            if (proc.has_visible_window || proc.session_id == 0) {
                return true;
            }
            if (auto pit = pid_to_proc_idx.find(proc.parent_pid); pit != pid_to_proc_idx.end()) {
                if (processes[pit->second].session_id == 0) {
                    return true;
                }
            }
        }
        return false;
    };

    auto find_group_root_pid = [&](const ProcessInfo& start) -> uint32_t {
        if (is_system_boundary(start)) {
            return start.pid;
        }

        // Unified native process-tree grouping:
        // Walk up parent_pid until hitting a system boundary or a dead parent,
        // stopping at any independently launched GUI app (has visible window AND different exe from its parent).
        const ProcessInfo* cur = &start;
        for (int depth = 0; depth < 24 && cur->parent_pid > 4 && cur->parent_pid != cur->pid; ++depth) {
            auto pit = pid_to_proc_idx.find(cur->parent_pid);
            if (pit == pid_to_proc_idx.end()) {
                break;
            }
            const auto& parent = processes[pit->second];
            if (is_system_boundary(parent)) {
                break;
            }
            const bool same_exe = (win::to_lower_ascii(cur->name) == win::to_lower_ascii(parent.name));
            if (cur->has_visible_window && !same_exe) {
                break;
            }
            cur = &parent;
        }
        return cur->pid;
    };

    // Pre-scan PackageFamilyName -> distinct non-empty app AUMIDs (excluding RuntimeBroker's
    // "!runtimebroker..." synthetic AUMID suffix).
    // Standard single-app UWP packages (<=1 app AUMID) aggregate strictly by PFN so companion
    // RuntimeBroker/backgroundTaskHost processes stay merged with their app.
    // Multi-app host packages (>=2 distinct app AUMIDs, e.g. MicrosoftWindows.Client.CBS
    // hosting Search + Continue + TextInputHost) split by AUMID.
    auto is_runtime_broker_aumid = [](const std::string& low_aumid) noexcept -> bool {
        const std::size_t bang = low_aumid.rfind('!');
        return (bang != std::string::npos) &&
               (low_aumid.compare(bang + 1, 13, "runtimebroker") == 0);
    };
    std::unordered_map<std::string, std::unordered_set<std::string>> pfn_aumids;
    for (const auto& p : processes) {
        if (!p.package_full_name.empty() && !p.aumid.empty()) {
            const std::string low_aumid = win::to_lower_ascii(p.aumid);
            if (!is_runtime_broker_aumid(low_aumid)) {
                pfn_aumids[extract_package_family_name(p.package_full_name)].insert(low_aumid);
            }
        }
    }

    std::unordered_map<std::string, std::size_t> key_to_idx;
    key_to_idx.reserve(processes.size());

    for (const auto& p : processes) {
        if (p.pid == 0) {
            continue;
        }

        const uint32_t root_pid = find_group_root_pid(p);
        const ProcessInfo* root_proc = &p;
        if (auto rit = pid_to_proc_idx.find(root_pid); rit != pid_to_proc_idx.end()) {
            root_proc = &processes[rit->second];
        }

        std::string base_key;
        if (!root_proc->package_full_name.empty()) {
            const std::string pfn = extract_package_family_name(root_proc->package_full_name);
            auto ait = pfn_aumids.find(pfn);
            const bool multi_app_pkg = (ait != pfn_aumids.end() && ait->second.size() > 1);
            if (multi_app_pkg && !root_proc->aumid.empty()) {
                const std::string low_aumid = win::to_lower_ascii(root_proc->aumid);
                base_key = is_runtime_broker_aumid(low_aumid) ? ("pfn:" + pfn) : ("aumid:" + low_aumid);
            } else {
                base_key = "pfn:" + pfn;
            }
        } else {
            base_key = "tree:" + std::to_string(root_pid);
        }
        auto it = key_to_idx.find(base_key);
        if (it == key_to_idx.end()) {
            ProcessGroup g;
            g.group_key = base_key;
            g.name = !root_proc->display_name.empty() ? root_proc->display_name : root_proc->name;
            g.primary_image_path = root_proc->image_path;
            g.category = root_proc->category;
            g.primary_pid = root_proc->pid;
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
                // Only promote primary_pid if current primary is not already an App with a window
                const ProcessInfo* cur_primary = nullptr;
                if (auto cpit = pid_to_proc_idx.find(g.primary_pid); cpit != pid_to_proc_idx.end()) {
                    cur_primary = &processes[cpit->second];
                }
                if (!cur_primary || (!cur_primary->has_visible_window && p.has_visible_window)) {
                    g.primary_pid = p.pid;
                    if (!p.image_path.empty()) {
                        g.primary_image_path = p.image_path;
                    }
                    if (!p.display_name.empty()) {
                        g.name = p.display_name;
                    }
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

    // Apply friendly group names matching Win11 TaskMgr (Explorer / single-window OS host / Start Menu shortcut)
    for (auto& g : groups) {
        if (auto pit = pid_to_proc_idx.find(g.primary_pid); pit != pid_to_proc_idx.end()) {
            const auto& prim = processes[pit->second];
            if (g.category == ProcessCategory::App && prim.package_full_name.empty()) {
                if (is_explorer_path(prim.image_path) && prim.has_visible_window) {
                    g.name = KTMT("File Explorer");
                } else {
                    std::string relaunch_name;
                    if (prim.has_visible_window && !prim.windows.empty()) {
                        relaunch_name = resolve_window_relaunch_display_name(prim.windows.front().hwnd);
                    }
                    if (!relaunch_name.empty()) {
                        g.name = std::move(relaunch_name);
                    } else if (prim.is_windows_os_binary && prim.has_visible_window && prim.windows.size() == 1 &&
                               !prim.windows.front().title.empty() &&
                               prim.windows.front().title.find(" - ") == std::string::npos) {
                        g.name = prim.windows.front().title;
                    } else {
                        const std::string sm_name = resolve_start_menu_app_name(g.primary_image_path);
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
    }

    return groups;
}

} // namespace ktm
