#include "ktm/process_etw_monitor.hpp"
#include "ktm/win_utils.hpp"

#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>
#include <TlHelp32.h>
#include <evntcons.h>
#include <evntrace.h>
#include <iphlpapi.h>
#include <tdh.h>
#include <winternl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace ktm {

namespace {

// Kernel MOF event class GUIDs
constexpr GUID kFileIoGuid = {
    0x90cbdc39, 0x4a3e, 0x11d1, {0x84, 0xf4, 0x00, 0x00, 0xf8, 0x04, 0x64, 0xe3}};
constexpr GUID kThreadGuid = {
    0x3d6fa8d1, 0xfe05, 0x11d0, {0x9d, 0xda, 0x00, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};
constexpr GUID kImageLoadGuid = {
    0x2cb15d1d, 0x5fc1, 0x11d2, {0xab, 0xe1, 0x00, 0xa0, 0xc9, 0x11, 0xf5, 0x18}};
constexpr GUID kTcpIpGuid = {
    0x9a280ac0, 0xc8e0, 0x11d1, {0x84, 0xe2, 0x00, 0xc0, 0x4f, 0xb9, 0x98, 0xa2}};
constexpr GUID kUdpIpGuid = {
    0xbf3a50c5, 0xa9c9, 0x4988, {0xa0, 0x05, 0x2d, 0xf0, 0xb7, 0xc8, 0x0f, 0x80}};

// Modern manifest-based Kernel ETW provider GUIDs (do not consume 8-slot SYSTEM_LOGGER_MODE pool)
constexpr GUID kKernelFileGuid = {
    0xedd08927, 0x9cc4, 0x4e65, {0xb9, 0x70, 0xc2, 0x56, 0x0f, 0xb5, 0xc2, 0x89}};
constexpr GUID kKernelNetworkGuid = {
    0x7dd42a49, 0x5329, 0x4832, {0x8d, 0xfd, 0x43, 0xd9, 0x79, 0x15, 0x3a, 0x88}};
constexpr GUID kKernelProcessGuid = {
    0x22fb2cd6, 0x0e7b, 0x422b, {0xa0, 0xc7, 0x2f, 0xad, 0x1f, 0xd0, 0xe7, 0x16}};

// User-mode DNS Client GUID
constexpr GUID kDnsClientGuid = {
    0x1c95126e, 0x7eea, 0x49a9, {0xa3, 0xfe, 0xa3, 0x78, 0xb0, 0x3d, 0xdb, 0x4d}};

constexpr size_t kMaxAggEntries = 600;
constexpr size_t kMaxEventItems = 400;
constexpr size_t kSnapshotAggLimit = 250;
constexpr size_t kSnapshotEventLimit = 200;

bool guid_eq(const GUID& a, const GUID& b) noexcept {
    return std::memcmp(&a, &b, sizeof(GUID)) == 0;
}

std::string now_time_str() {
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02u:%02u:%02u.%03u",
                  st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buf;
}

std::string fmt_ipv4_net(DWORD addr_net) {
    char buf[INET_ADDRSTRLEN]{};
    IN_ADDR ia{};
    ia.S_un.S_addr = addr_net;
    if (::inet_ntop(AF_INET, &ia, buf, sizeof(buf))) {
        return buf;
    }
    return "0.0.0.0";
}

std::string fmt_ipv6_bytes(const uint8_t addr[16]) {
    char buf[INET6_ADDRSTRLEN]{};
    if (::inet_ntop(AF_INET6, addr, buf, sizeof(buf))) {
        return buf;
    }
    return "::";
}

const char* tcp_state_str(DWORD state) noexcept {
    switch (state) {
        case MIB_TCP_STATE_CLOSED:     return "CLOSED";
        case MIB_TCP_STATE_LISTEN:     return "LISTEN";
        case MIB_TCP_STATE_SYN_SENT:   return "SYN_SENT";
        case MIB_TCP_STATE_SYN_RCVD:   return "SYN_RCVD";
        case MIB_TCP_STATE_ESTAB:      return "ESTABLISHED";
        case MIB_TCP_STATE_FIN_WAIT1:  return "FIN_WAIT1";
        case MIB_TCP_STATE_FIN_WAIT2:  return "FIN_WAIT2";
        case MIB_TCP_STATE_CLOSE_WAIT: return "CLOSE_WAIT";
        case MIB_TCP_STATE_CLOSING:    return "CLOSING";
        case MIB_TCP_STATE_LAST_ACK:   return "LAST_ACK";
        case MIB_TCP_STATE_TIME_WAIT:  return "TIME_WAIT";
        case MIB_TCP_STATE_DELETE_TCB: return "DELETE_TCB";
        default:                       return "ACTIVE";
    }
}

std::vector<std::pair<std::string, std::string>> build_volume_drive_map() {
    std::vector<std::pair<std::string, std::string>> out;
    wchar_t drives[512]{};
    DWORD len = ::GetLogicalDriveStringsW(static_cast<DWORD>(std::size(drives) - 1), drives);
    if (len == 0) return out;
    for (const wchar_t* p = drives; *p != L'\0'; p += std::wcslen(p) + 1) {
        wchar_t drive_root[4] = {p[0], L':', L'\0', L'\0'};
        wchar_t dev[512]{};
        if (::QueryDosDeviceW(drive_root, dev, static_cast<DWORD>(std::size(dev))) > 0) {
            out.emplace_back(win::wide_to_utf8(dev), win::wide_to_utf8(drive_root));
        }
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        return a.first.size() > b.first.size();
    });
    return out;
}

std::string normalize_nt_path(const std::string& path,
                              const std::vector<std::pair<std::string, std::string>>& vol_map) {
    if (path.rfind("\\Device\\", 0) != 0) return path;
    for (const auto& kv : vol_map) {
        if (path.size() >= kv.first.size() &&
            _strnicmp(path.c_str(), kv.first.c_str(), kv.first.size()) == 0 &&
            (path.size() == kv.first.size() || path[kv.first.size()] == '\\')) {
            return kv.second + path.substr(kv.first.size());
        }
    }
    return path;
}

template <typename T>
void push_ring(std::deque<T>& q, T&& item, size_t max_len = kMaxEventItems) {
    if (q.size() >= max_len) {
        q.pop_front();
    }
    q.push_back(std::move(item));
}

bool enable_privilege(const wchar_t* priv_name) noexcept {
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        return false;
    }
    LUID luid{};
    bool ok = false;
    if (::LookupPrivilegeValueW(nullptr, priv_name, &luid)) {
        TOKEN_PRIVILEGES tp{};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        ok = ::AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr) != FALSE &&
             ::GetLastError() == ERROR_SUCCESS;
    }
    ::CloseHandle(token);
    return ok;
}

using NtQueryInformationThreadFn = NTSTATUS(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);

uint64_t query_thread_start_addr(uint32_t tid) noexcept {
    static const NtQueryInformationThreadFn pNtQuery = []() -> NtQueryInformationThreadFn {
        HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<NtQueryInformationThreadFn>(
                           ::GetProcAddress(ntdll, "NtQueryInformationThread"))
                     : nullptr;
    }();
    if (!pNtQuery) return 0;

    HANDLE hThread = ::OpenThread(THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!hThread) {
        hThread = ::OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid);
    }
    if (!hThread) return 0;
    PVOID addr = nullptr;
    ULONG ret_len = 0;
    constexpr ULONG kThreadQuerySetWin32StartAddress = 9;
    const NTSTATUS st = pNtQuery(hThread, kThreadQuerySetWin32StartAddress, &addr, sizeof(addr), &ret_len);
    ::CloseHandle(hThread);
    return (st == 0) ? reinterpret_cast<uint64_t>(addr) : 0;
}

std::string resolve_addr_in_modules(uint64_t addr, const std::unordered_map<uint64_t, EtwModuleItem>& mods) {
    if (addr == 0) return {};
    for (const auto& kv : mods) {
        const auto& m = kv.second;
        if (addr >= m.base_address && addr < m.base_address + m.size_bytes) {
            char buf[64]{};
            std::snprintf(buf, sizeof(buf), "+0x%llX",
                          static_cast<unsigned long long>(addr - m.base_address));
            return m.name + buf;
        }
    }
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(addr));
    return buf;
}

struct TdhPropMap {
    std::string task_name;
    std::string opcode_name;
    std::unordered_map<std::string, std::string> props;
};

bool extract_tdh_properties(PEVENT_RECORD record, TdhPropMap& out,
                            std::vector<uint8_t>& info_buf,
                            std::vector<wchar_t>& fmt_buf) {
    if (!record) return false;
    ULONG buf_sz = static_cast<ULONG>(info_buf.size());
    if (buf_sz < 4096) {
        info_buf.resize(4096);
        buf_sz = 4096;
    }
    TDHSTATUS st = ::TdhGetEventInformation(
        record, 0, nullptr, reinterpret_cast<PTRACE_EVENT_INFO>(info_buf.data()), &buf_sz);
    if (st == ERROR_INSUFFICIENT_BUFFER) {
        info_buf.resize(buf_sz);
        st = ::TdhGetEventInformation(
            record, 0, nullptr, reinterpret_cast<PTRACE_EVENT_INFO>(info_buf.data()), &buf_sz);
    }
    if (st != ERROR_SUCCESS) return false;

    auto* info = reinterpret_cast<PTRACE_EVENT_INFO>(info_buf.data());
    if (info->TaskNameOffset != 0) {
        out.task_name = win::wide_to_utf8(reinterpret_cast<const wchar_t*>(info_buf.data() + info->TaskNameOffset));
    }
    if (info->OpcodeNameOffset != 0) {
        out.opcode_name = win::wide_to_utf8(reinterpret_cast<const wchar_t*>(info_buf.data() + info->OpcodeNameOffset));
    }

    const USHORT ptr_sz = (record->EventHeader.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) ? 4 : 8;
    const BYTE* user_data = static_cast<const BYTE*>(record->UserData);
    const BYTE* user_end = user_data + record->UserDataLength;
    if (fmt_buf.size() < 2048) fmt_buf.resize(2048);

    std::vector<USHORT> prop_u16_vals(info->TopLevelPropertyCount, 0);
    for (ULONG i = 0; i < info->TopLevelPropertyCount; ++i) {
        const EVENT_PROPERTY_INFO& epi = info->EventPropertyInfoArray[i];
        // Struct, dynamic-count, or fixed-count array properties cannot be skipped without losing byte alignment.
        if ((epi.Flags & PropertyStruct) || (epi.Flags & PropertyParamCount) || epi.count > 1) break;
        if (epi.NameOffset == 0) break;
        std::string pname = win::wide_to_utf8(reinterpret_cast<const wchar_t*>(info_buf.data() + epi.NameOffset));
        if (user_data >= user_end) break;

        USHORT prop_len = epi.length;
        if (epi.Flags & PropertyParamLength) {
            if (epi.lengthPropertyIndex < i) {
                prop_len = prop_u16_vals[epi.lengthPropertyIndex];
            } else {
                break;
            }
        }

        USHORT consumed = 0;
        ULONG fmt_sz = static_cast<ULONG>(fmt_buf.size() * sizeof(wchar_t));
        TDHSTATUS pst = ::TdhFormatProperty(
            info, nullptr, ptr_sz,
            epi.nonStructType.InType, epi.nonStructType.OutType,
            prop_len, static_cast<USHORT>(user_end - user_data),
            const_cast<PBYTE>(user_data), &fmt_sz, fmt_buf.data(), &consumed);
        if (pst == ERROR_INSUFFICIENT_BUFFER) {
            fmt_buf.resize(fmt_sz / sizeof(wchar_t) + 16);
            fmt_sz = static_cast<ULONG>(fmt_buf.size() * sizeof(wchar_t));
            pst = ::TdhFormatProperty(
                info, nullptr, ptr_sz,
                epi.nonStructType.InType, epi.nonStructType.OutType,
                prop_len, static_cast<USHORT>(user_end - user_data),
                const_cast<PBYTE>(user_data), &fmt_sz, fmt_buf.data(), &consumed);
        }
        if (pst == ERROR_SUCCESS) {
            std::string val = win::wide_to_utf8(fmt_buf.data());
            if (!val.empty()) {
                char* ep = nullptr;
                unsigned long long parsed = std::strtoull(val.c_str(), &ep, 0);
                if (ep && *ep == '\0' && parsed <= 0xFFFFu) {
                    prop_u16_vals[i] = static_cast<USHORT>(parsed);
                }
            }
            out.props[pname] = std::move(val);
            user_data += consumed;
        } else {
            break;
        }
    }
    return true;
}

const std::string& first_prop(const TdhPropMap& m, std::initializer_list<const char*> keys) {
    static const std::string kEmpty;
    for (const char* k : keys) {
        auto it = m.props.find(k);
        if (it != m.props.end() && !it->second.empty()) return it->second;
    }
    return kEmpty;
}

uint64_t parse_u64(const std::string& s) noexcept {
    if (s.empty()) return 0;
    return std::strtoull(s.c_str(), nullptr, 0);
}

uint32_t parse_u32(const std::string& s) noexcept {
    if (s.empty()) return 0;
    return static_cast<uint32_t>(std::strtoul(s.c_str(), nullptr, 0));
}

std::string read_utf16z(const uint8_t* ptr, size_t max_bytes) {
    if (!ptr || max_bytes < 2) return {};
    const wchar_t* w = reinterpret_cast<const wchar_t*>(ptr);
    size_t max_chars = max_bytes / 2;
    size_t len = 0;
    while (len < max_chars && w[len] != L'\0') ++len;
    if (len == 0) return {};
    return win::wide_to_utf8(std::wstring(w, len));
}

} // namespace

struct ProcessEtwMonitor::Impl {
    explicit Impl(uint32_t p) : pid(p), vol_map(build_volume_drive_map()) {
        enable_privilege(SE_DEBUG_NAME);
        ctrl_thread = std::thread([this]() { ctrl_loop(); });
    }

    ~Impl() {
        {
            std::lock_guard<std::mutex> clk(cb_mutex);
            on_data_ready = nullptr;
        }
        {
            std::lock_guard<std::mutex> lk(ctrl_mutex);
            ctrl_stop = true;
        }
        ctrl_cv.notify_all();
        if (ctrl_thread.joinable()) ctrl_thread.join();
        stop_sessions();
    }

    uint32_t pid = 0;
    std::vector<std::pair<std::string, std::string>> vol_map;
    std::atomic<uint32_t> enabled_mask{0};
    std::atomic<bool> paused{false};

    std::mutex ctrl_mutex;
    std::condition_variable ctrl_cv;
    bool ctrl_stop = false;
    bool ctrl_reconfig_pending = false;
    bool ctrl_refresh_tm_pending = false;
    bool ctrl_refresh_net_pending = false;
    uint32_t ctrl_wanted_mask = 0;
    std::thread ctrl_thread;

    void ctrl_loop() {
        for (;;) {
            bool do_reconfig = false;
            bool do_refresh_tm = false;
            bool do_refresh_net = false;
            uint32_t mask = 0;
            {
                std::unique_lock<std::mutex> lk(ctrl_mutex);
                ctrl_cv.wait(lk, [this]() {
                    return ctrl_stop || ctrl_reconfig_pending ||
                           ctrl_refresh_tm_pending || ctrl_refresh_net_pending;
                });
                if (ctrl_stop) break;
                if (ctrl_reconfig_pending) {
                    do_reconfig = true;
                    mask = ctrl_wanted_mask;
                    ctrl_reconfig_pending = false;
                }
                if (ctrl_refresh_tm_pending) {
                    do_refresh_tm = true;
                    ctrl_refresh_tm_pending = false;
                }
                if (ctrl_refresh_net_pending) {
                    do_refresh_net = true;
                    ctrl_refresh_net_pending = false;
                }
            }
            if (do_refresh_tm) {
                refresh_threads_and_modules_sync();
                notify_ready(true);
            }
            if (do_refresh_net) {
                refresh_net_connections_sync();
                notify_ready(true);
            }
            if (do_reconfig) {
                reconfigure_sessions(mask);
                initializing.store(false, std::memory_order_release);
                notify_ready(true);
            }
        }
    }

    mutable std::mutex data_mutex;
    bool kernel_active = false;
    bool user_active = false;
    std::atomic<bool> initializing{false};
    bool requires_elevation = false;
    std::string status_message;
    uint64_t total_events = 0;
    uint64_t data_seq = 0;

    std::mutex cb_mutex;
    std::function<void()> on_data_ready;
    std::chrono::steady_clock::time_point last_notify_ts{};

    void notify_ready(bool force = false) {
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lk(cb_mutex);
            if (!on_data_ready) return;
            const auto now = std::chrono::steady_clock::now();
            if (!force && last_notify_ts.time_since_epoch().count() != 0 &&
                std::chrono::duration_cast<std::chrono::milliseconds>(now - last_notify_ts).count() < 180) {
                return;
            }
            last_notify_ts = now;
            cb = on_data_ready;
        }
        if (cb) cb();
    }

    std::unordered_map<uint64_t, std::string> file_objects;
    std::unordered_set<uint32_t> known_tids;

    std::unordered_map<std::string, EtwFileIoAgg> file_aggs;
    std::deque<EtwFileIoEvent> file_events;
    std::unordered_map<uint32_t, EtwThreadItem> threads_map;
    std::unordered_map<uint64_t, EtwModuleItem> modules_map;
    std::unordered_map<std::string, EtwNetFlowItem> net_flows;
    std::deque<EtwDnsEvent> dns_events;

    std::mutex session_mutex;
    TRACEHANDLE kernel_session = 0;
    TRACEHANDLE kernel_trace = INVALID_PROCESSTRACE_HANDLE;
    std::thread kernel_thread;
    TRACEHANDLE user_session = 0;
    TRACEHANDLE user_trace = INVALID_PROCESSTRACE_HANDLE;
    std::thread user_thread;

    void refresh_threads_and_modules_sync() {
        std::unordered_map<uint64_t, EtwModuleItem> mmap;
        for (int attempt = 0; attempt < 5; ++attempt) {
            HANDLE hSnapM = ::CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
            if (hSnapM != INVALID_HANDLE_VALUE) {
                MODULEENTRY32W me{};
                me.dwSize = sizeof(me);
                if (::Module32FirstW(hSnapM, &me)) {
                    do {
                        EtwModuleItem m;
                        m.name = win::wide_to_utf8(me.szModule);
                        m.path = win::wide_to_utf8(me.szExePath);
                        m.base_address = reinterpret_cast<uint64_t>(me.modBaseAddr);
                        m.size_bytes = me.modBaseSize;
                        mmap[m.base_address] = std::move(m);
                    } while (::Module32NextW(hSnapM, &me));
                }
                ::CloseHandle(hSnapM);
                break;
            }
            if (::GetLastError() != ERROR_BAD_LENGTH) break;
            ::Sleep(2);
        }

        // Fallback to existing cached modules if snapshot transiently failed
        std::unordered_map<uint32_t, EtwThreadItem> prev_threads;
        {
            std::lock_guard<std::mutex> lock(data_mutex);
            if (mmap.empty()) {
                mmap = modules_map;
            }
            prev_threads = threads_map;
        }

        std::unordered_map<uint32_t, EtwThreadItem> tmap;
        std::unordered_set<uint32_t> tids;
        HANDLE hSnapT = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (hSnapT != INVALID_HANDLE_VALUE) {
            THREADENTRY32 te{};
            te.dwSize = sizeof(te);
            if (::Thread32First(hSnapT, &te)) {
                do {
                    if (te.th32OwnerProcessID == pid) {
                        tids.insert(te.th32ThreadID);
                        EtwThreadItem item;
                        item.tid = te.th32ThreadID;
                        item.base_priority = te.tpBasePri;
                        item.start_address = query_thread_start_addr(te.th32ThreadID);
                        if (item.start_address == 0) {
                            if (auto pit = prev_threads.find(item.tid); pit != prev_threads.end()) {
                                item.start_address = pit->second.start_address;
                                item.start_symbol = pit->second.start_symbol;
                            }
                        }
                        if (item.start_address != 0 && item.start_symbol.empty()) {
                            item.start_symbol = resolve_addr_in_modules(item.start_address, mmap);
                        }
                        item.state = "Running";
                        tmap[item.tid] = std::move(item);
                    }
                } while (::Thread32Next(hSnapT, &te));
            }
            ::CloseHandle(hSnapT);
        }

        std::lock_guard<std::mutex> lock(data_mutex);
        known_tids = std::move(tids);
        if (!tmap.empty()) threads_map = std::move(tmap);
        if (!mmap.empty()) modules_map = std::move(mmap);
        data_seq++;
    }

    void refresh_net_connections_sync() {
        std::vector<EtwNetFlowItem> active_conns;

        auto add_conn = [&](const char* proto, std::string loc, std::string rem, std::string st) {
            EtwNetFlowItem f;
            f.protocol = proto;
            f.local_endpoint = std::move(loc);
            f.remote_endpoint = std::move(rem);
            f.state = std::move(st);
            active_conns.push_back(std::move(f));
        };

        // TCPv4
        {
            ULONG sz = 0;
            if (::GetExtendedTcpTable(nullptr, &sz, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == ERROR_INSUFFICIENT_BUFFER && sz > 0) {
                std::vector<uint8_t> buf(sz);
                if (::GetExtendedTcpTable(buf.data(), &sz, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
                    const auto* tbl = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buf.data());
                    for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                        const auto& r = tbl->table[i];
                        if (r.dwOwningPid != pid) continue;
                        const uint16_t lp = ::ntohs(static_cast<u_short>(r.dwLocalPort & 0xFFFFu));
                        const uint16_t rp = (r.dwState == MIB_TCP_STATE_LISTEN) ? 0 : ::ntohs(static_cast<u_short>(r.dwRemotePort & 0xFFFFu));
                        std::string loc = fmt_ipv4_net(r.dwLocalAddr) + ":" + std::to_string(lp);
                        std::string rem = (r.dwState == MIB_TCP_STATE_LISTEN)
                            ? "*:*"
                            : (fmt_ipv4_net(r.dwRemoteAddr) + ":" + std::to_string(rp));
                        add_conn("TCP", std::move(loc), std::move(rem), tcp_state_str(r.dwState));
                    }
                }
            }
        }
        // TCPv6
        {
            ULONG sz = 0;
            if (::GetExtendedTcpTable(nullptr, &sz, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) == ERROR_INSUFFICIENT_BUFFER && sz > 0) {
                std::vector<uint8_t> buf(sz);
                if (::GetExtendedTcpTable(buf.data(), &sz, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
                    const auto* tbl = reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(buf.data());
                    for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                        const auto& r = tbl->table[i];
                        if (r.dwOwningPid != pid) continue;
                        const uint16_t lp = ::ntohs(static_cast<u_short>(r.dwLocalPort & 0xFFFFu));
                        const uint16_t rp = (r.dwState == MIB_TCP_STATE_LISTEN) ? 0 : ::ntohs(static_cast<u_short>(r.dwRemotePort & 0xFFFFu));
                        std::string loc = "[" + fmt_ipv6_bytes(r.ucLocalAddr) + "]:" + std::to_string(lp);
                        std::string rem = (r.dwState == MIB_TCP_STATE_LISTEN)
                            ? "*:*"
                            : ("[" + fmt_ipv6_bytes(r.ucRemoteAddr) + "]:" + std::to_string(rp));
                        add_conn("TCP", std::move(loc), std::move(rem), tcp_state_str(r.dwState));
                    }
                }
            }
        }
        // UDPv4
        {
            ULONG sz = 0;
            if (::GetExtendedUdpTable(nullptr, &sz, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) == ERROR_INSUFFICIENT_BUFFER && sz > 0) {
                std::vector<uint8_t> buf(sz);
                if (::GetExtendedUdpTable(buf.data(), &sz, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) == NO_ERROR) {
                    const auto* tbl = reinterpret_cast<const MIB_UDPTABLE_OWNER_PID*>(buf.data());
                    for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                        const auto& r = tbl->table[i];
                        if (r.dwOwningPid != pid) continue;
                        const uint16_t lp = ::ntohs(static_cast<u_short>(r.dwLocalPort & 0xFFFFu));
                        add_conn("UDP", fmt_ipv4_net(r.dwLocalAddr) + ":" + std::to_string(lp), "*:*", "BOUND");
                    }
                }
            }
        }

        if (active_conns.empty()) return;

        std::lock_guard<std::mutex> lock(data_mutex);
        for (auto& c : active_conns) {
            std::string key = c.protocol + "|" + c.local_endpoint + "|" + c.remote_endpoint;
            auto it = net_flows.find(key);
            if (it != net_flows.end()) {
                it->second.state = c.state;
            } else if (net_flows.size() < 500) {
                net_flows.emplace(std::move(key), std::move(c));
            }
        }
        data_seq++;
    }

    static ULONG WINAPI buffer_cb(PEVENT_TRACE_LOGFILEW /*log*/) {
        return TRUE;
    }

    static VOID WINAPI event_cb(PEVENT_RECORD record) {
        if (!record || !record->UserContext) return;
        auto* self = static_cast<Impl*>(record->UserContext);
        if (self->paused.load(std::memory_order_relaxed)) return;
        self->on_event(record);
    }

    void on_event(PEVENT_RECORD record) {
        thread_local std::vector<uint8_t> info_buf;
        thread_local std::vector<wchar_t> fmt_buf;

        const GUID& prov = record->EventHeader.ProviderId;
        const uint32_t ev_pid = record->EventHeader.ProcessId;
        const uint32_t ev_tid = record->EventHeader.ThreadId;
        const uint8_t opcode = record->EventHeader.EventDescriptor.Opcode;

        // 1) Fast binary parser for Kernel-Network / Kernel MOF TcpIp & UdpIp
        // (EventHeader.ProcessId is often 0xFFFFFFFF; real PID is at UserData offset 0!)
        if (guid_eq(prov, kKernelNetworkGuid) || guid_eq(prov, kTcpIpGuid) || guid_eq(prov, kUdpIpGuid)) {
            if (!record->UserData || record->UserDataLength < 20) return;
            const auto* bytes = static_cast<const uint8_t*>(record->UserData);
            uint32_t net_pid = 0;
            uint32_t net_sz = 0;
            std::memcpy(&net_pid, bytes, 4);
            std::memcpy(&net_sz, bytes + 4, 4);
            if (net_pid != pid) return;

            const bool is_tcp = guid_eq(prov, kTcpIpGuid) ||
                                (guid_eq(prov, kKernelNetworkGuid) && record->EventHeader.EventDescriptor.Task == 10);
            const std::string proto = is_tcp ? "TCP" : "UDP";
            const bool is_v6 = (opcode >= 26 && opcode <= 34) || (opcode >= 58 && opcode <= 65);
            // Send opcodes: 10/26 (TCP Send), 12/28 (Connect), 42/58 (UDP Send)
            const bool is_send = (opcode == 10 || opcode == 26 || opcode == 12 || opcode == 28 || opcode == 42 || opcode == 58);

            std::string loc;
            std::string rem;
            if (!is_v6 && record->UserDataLength >= 20) {
                DWORD daddr = 0, saddr = 0;
                uint16_t dport = 0, sport = 0;
                std::memcpy(&daddr, bytes + 8, 4);
                std::memcpy(&saddr, bytes + 12, 4);
                std::memcpy(&dport, bytes + 16, 2);
                std::memcpy(&sport, bytes + 18, 2);
                loc = fmt_ipv4_net(saddr) + ":" + std::to_string(::ntohs(sport));
                rem = fmt_ipv4_net(daddr) + ":" + std::to_string(::ntohs(dport));
            } else if (is_v6 && record->UserDataLength >= 44) {
                uint16_t dport = 0, sport = 0;
                std::memcpy(&dport, bytes + 40, 2);
                std::memcpy(&sport, bytes + 42, 2);
                loc = "[" + fmt_ipv6_bytes(bytes + 24) + "]:" + std::to_string(::ntohs(sport));
                rem = "[" + fmt_ipv6_bytes(bytes + 8) + "]:" + std::to_string(::ntohs(dport));
            } else {
                return;
            }

            std::string key = proto + "|" + loc + "|" + rem;
            {
                std::lock_guard<std::mutex> lock(data_mutex);
                total_events++;
                data_seq++;
                if (net_flows.size() < 500 || net_flows.count(key)) {
                    auto& f = net_flows[key];
                    f.protocol = proto;
                    f.local_endpoint = std::move(loc);
                    f.remote_endpoint = std::move(rem);
                    if (f.state.empty()) f.state = "ACTIVE";
                    f.packet_count++;
                    if (is_send) f.send_bytes += net_sz;
                    else f.recv_bytes += net_sz;
                }
            }
            notify_ready(false);
            return;
        }

        // 2) Kernel-File / FileIo (with Rundown path mapping + binary fallback)
        if (guid_eq(prov, kKernelFileGuid) || guid_eq(prov, kFileIoGuid)) {
            const bool is_kfile = guid_eq(prov, kKernelFileGuid);
            const uint16_t ev_id = record->EventHeader.EventDescriptor.Id;
            const bool is_name_or_rundown = is_kfile
                ? (ev_id == 10 || ev_id == 11)
                : (opcode == 0 || opcode == 32 || opcode == 35 || opcode == 36);
            TdhPropMap tdh;
            const bool tdh_ok = extract_tdh_properties(record, tdh, info_buf, fmt_buf);

            uint64_t fobj = 0;
            uint32_t ttid = 0;
            uint64_t io_sz = 0;
            std::string raw_fname;
            std::string op;
            if (is_kfile) {
                switch (ev_id) {
                case 12: op = "Create"; break;
                case 13: op = "Cleanup"; break;
                case 14: op = "Close"; break;
                case 15: op = "Read"; break;
                case 16: op = "Write"; break;
                case 17: op = "SetInfo"; break;
                case 18:
                case 26: op = "Delete"; break;
                case 19:
                case 27: op = "Rename"; break;
                default: op = "Op " + std::to_string(ev_id); break;
                }
            } else {
                op = tdh_ok && !tdh.opcode_name.empty() ? tdh.opcode_name : ("Op " + std::to_string(opcode));
            }

            if (tdh_ok) {
                fobj = parse_u64(first_prop(tdh, {"FileObject", "FileKey"}));
                ttid = parse_u32(first_prop(tdh, {"TTID", "ThreadId"}));
                io_sz = parse_u64(first_prop(tdh, {"IoSize", "TransferSize"}));
                raw_fname = first_prop(tdh, {"OpenPath", "FileName"});
            } else if (!is_kfile && record->UserData && record->UserDataLength >= 16) {
                const auto* b = static_cast<const uint8_t*>(record->UserData);
                if (is_name_or_rundown && record->UserDataLength > 10) {
                    std::memcpy(&fobj, b, 8);
                    raw_fname = read_utf16z(b + 8, record->UserDataLength - 8);
                } else if ((opcode == 67 || opcode == 68) && record->UserDataLength >= 32) {
                    op = (opcode == 67) ? "Read" : "Write";
                    std::memcpy(&fobj, b + 16, 8);
                    std::memcpy(&ttid, b + 24, 4);
                    uint32_t sz32 = 0;
                    std::memcpy(&sz32, b + 28, 4);
                    io_sz = sz32;
                } else if (opcode == 64 && record->UserDataLength > 28) {
                    op = "Create";
                    std::memcpy(&fobj, b + 8, 8);
                    std::memcpy(&ttid, b + 16, 4);
                    raw_fname = read_utf16z(b + 28, record->UserDataLength - 28);
                }
            }

            std::string fname = raw_fname.empty() ? std::string() : normalize_nt_path(raw_fname, vol_map);
            if (!fname.empty() && fobj != 0) {
                std::lock_guard<std::mutex> lock(data_mutex);
                if (file_objects.size() > 16384) file_objects.clear();
                file_objects[fobj] = fname;
            }
            if (is_name_or_rundown) {
                // Only cache FileObject -> path mapping from Rundown/Name events; do not count as I/O
                return;
            }

            bool is_target = (ev_pid == pid);
            if (!is_target) {
                std::lock_guard<std::mutex> lock(data_mutex);
                if ((ev_tid != 0 && known_tids.count(ev_tid) > 0) ||
                    (ttid != 0 && known_tids.count(ttid) > 0)) {
                    is_target = true;
                }
            }
            if (!is_target) return;

            std::string path = fname;
            if (path.empty() && fobj != 0) {
                std::lock_guard<std::mutex> lock(data_mutex);
                auto it = file_objects.find(fobj);
                if (it != file_objects.end()) path = it->second;
            }
            if (path.empty()) return;

            const bool is_read = (op.find("Read") != std::string::npos);
            const bool is_write = (op.find("Write") != std::string::npos);

            {
                std::lock_guard<std::mutex> lock(data_mutex);
                total_events++;
                data_seq++;
                if (file_aggs.size() < kMaxAggEntries || file_aggs.count(path)) {
                    auto& agg = file_aggs[path];
                    agg.path = path;
                    if (is_read) {
                        agg.read_ops++;
                        agg.read_bytes += io_sz;
                    } else if (is_write) {
                        agg.write_ops++;
                        agg.write_bytes += io_sz;
                    } else {
                        agg.other_ops++;
                    }
                }
                push_ring(file_events, EtwFileIoEvent{now_time_str(), op, path, io_sz});
            }
            notify_ready(false);
            return;
        }

        // 3) DNS Client (allow matching EventHeader.ProcessId OR ProcessId property)
        if (guid_eq(prov, kDnsClientGuid)) {
            TdhPropMap tdh;
            if (!extract_tdh_properties(record, tdh, info_buf, fmt_buf)) return;
            const uint32_t prop_pid = parse_u32(first_prop(tdh, {"ProcessId"}));
            if (ev_pid != pid && prop_pid != pid) return;

            const std::string& qname = first_prop(tdh, {"QueryName"});
            if (qname.empty()) return;
            const std::string& qtype = first_prop(tdh, {"QueryType"});
            const std::string& qres = first_prop(tdh, {"QueryResults", "Address"});
            const uint32_t qst = parse_u32(first_prop(tdh, {"QueryStatus", "Status"}));
            {
                std::lock_guard<std::mutex> lock(data_mutex);
                total_events++;
                data_seq++;
                push_ring(dns_events, EtwDnsEvent{now_time_str(), qname, qtype, qres, qst});
            }
            notify_ready(false);
            return;
        }

        // 4) Kernel-Process / Thread / ImageLoad
        if (guid_eq(prov, kKernelProcessGuid) || guid_eq(prov, kThreadGuid) || guid_eq(prov, kImageLoadGuid)) {
            const bool is_kproc = guid_eq(prov, kKernelProcessGuid);
            const uint16_t ev_id = record->EventHeader.EventDescriptor.Id;
            if (is_kproc && ev_id != 3 && ev_id != 4 && ev_id != 5 && ev_id != 6) return;

            TdhPropMap tdh;
            if (!extract_tdh_properties(record, tdh, info_buf, fmt_buf)) return;
            const uint32_t prop_pid = parse_u32(first_prop(tdh, {"ProcessId", "ProcessID"}));
            if (ev_pid != pid && prop_pid != pid) return;

            if (guid_eq(prov, kThreadGuid) || (is_kproc && (ev_id == 3 || ev_id == 4))) {
                const uint32_t tid = parse_u32(first_prop(tdh, {"TThreadId", "ThreadId", "ThreadID"}));
                {
                    std::lock_guard<std::mutex> lock(data_mutex);
                    total_events++;
                    data_seq++;
                    if (tid != 0) {
                        const bool is_start = is_kproc ? (ev_id == 3) : (opcode == 1 || opcode == 3);
                        const bool is_stop = is_kproc ? (ev_id == 4) : (opcode == 2 || opcode == 4);
                        if (is_start) {
                            known_tids.insert(tid);
                            auto& t = threads_map[tid];
                            t.tid = tid;
                            t.start_address = parse_u64(first_prop(tdh, {"Win32StartAddr", "StartAddr"}));
                            t.start_symbol = t.start_address ? resolve_addr_in_modules(t.start_address, modules_map) : "";
                            t.state = "Running";
                        } else if (is_stop) {
                            known_tids.erase(tid);
                            if (auto it = threads_map.find(tid); it != threads_map.end()) {
                                it->second.state = "Exited";
                            }
                            if (threads_map.size() > 512) {
                                for (auto it = threads_map.begin(); it != threads_map.end() && threads_map.size() > 256;) {
                                    if (it->second.state == "Exited") it = threads_map.erase(it);
                                    else ++it;
                                }
                            }
                        }
                    }
                }
                notify_ready(false);
            } else {
                const bool is_unload = (is_kproc && ev_id == 6) || (!is_kproc && opcode == 2);
                const uint64_t base = parse_u64(first_prop(tdh, {"ImageBase"}));
                if (is_unload) {
                    if (base != 0) {
                        std::lock_guard<std::mutex> lock(data_mutex);
                        total_events++;
                        data_seq++;
                        modules_map.erase(base);
                    }
                    notify_ready(false);
                } else {
                    const std::string& raw_path = first_prop(tdh, {"FileName", "ImageName"});
                    const uint32_t sz = parse_u32(first_prop(tdh, {"ImageSize"}));
                    if (!raw_path.empty()) {
                        std::string path = normalize_nt_path(raw_path, vol_map);
                        const auto slash = path.find_last_of("\\/");
                        std::string name = (slash != std::string::npos) ? path.substr(slash + 1) : path;
                        {
                            std::lock_guard<std::mutex> lock(data_mutex);
                            total_events++;
                            data_seq++;
                            auto& m = modules_map[base];
                            m.name = name;
                            m.path = std::move(path);
                            m.base_address = base;
                            m.size_bytes = sz;
                            m.loaded_via_etw = true;
                        }
                        notify_ready(false);
                    }
                }
            }
        }
    }

    void stop_sessions() {
        std::lock_guard<std::mutex> lock(session_mutex);
        // Stop session FIRST so ProcessTrace() unblocks immediately (same pattern as network_monitor.cpp)
        if (kernel_session != 0) {
            std::wstring sname = L"KTMProcKTrace_" + std::to_wstring(pid);
            std::vector<uint8_t> buf(sizeof(EVENT_TRACE_PROPERTIES) + 512, 0);
            auto* props = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(buf.data());
            props->Wnode.BufferSize = static_cast<ULONG>(buf.size());
            props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
            ::ControlTraceW(kernel_session, sname.c_str(), props, EVENT_TRACE_CONTROL_STOP);
            kernel_session = 0;
        }
        if (kernel_trace != INVALID_PROCESSTRACE_HANDLE) {
            ::CloseTrace(kernel_trace);
            kernel_trace = INVALID_PROCESSTRACE_HANDLE;
        }
        if (kernel_thread.joinable()) kernel_thread.join();

        if (user_session != 0) {
            std::wstring sname = L"KTMProcTrace_" + std::to_wstring(pid);
            std::vector<uint8_t> buf(sizeof(EVENT_TRACE_PROPERTIES) + 512, 0);
            auto* props = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(buf.data());
            props->Wnode.BufferSize = static_cast<ULONG>(buf.size());
            props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
            ::ControlTraceW(user_session, sname.c_str(), props, EVENT_TRACE_CONTROL_STOP);
            user_session = 0;
        }
        if (user_trace != INVALID_PROCESSTRACE_HANDLE) {
            ::CloseTrace(user_trace);
            user_trace = INVALID_PROCESSTRACE_HANDLE;
        }
        if (user_thread.joinable()) user_thread.join();
    }

    void reconfigure_sessions(uint32_t mask) {
        stop_sessions();
        std::lock_guard<std::mutex> slock(session_mutex);
        if (mask == 0) {
            std::lock_guard<std::mutex> dlock(data_mutex);
            kernel_active = false;
            user_active = false;
            status_message.clear();
            return;
        }

        bool k_ok = false;
        bool u_ok = false;
        bool need_elev = false;
        std::string msg;

        // Use a single regular real-time ETW session (EVENT_TRACE_REAL_TIME_MODE) with modern
        // manifest-based Kernel providers so we never hit the 8-session SYSTEM_LOGGER_MODE limit (err 1450).
        {
            std::wstring sname = L"KTMProcTrace_" + std::to_wstring(pid);
            std::vector<uint8_t> buf(sizeof(EVENT_TRACE_PROPERTIES) + 512, 0);
            auto init_props = [&](EVENT_TRACE_PROPERTIES* p) {
                std::memset(buf.data(), 0, buf.size());
                p->Wnode.BufferSize = static_cast<ULONG>(buf.size());
                p->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
                p->Wnode.ClientContext = 1;
                p->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
                p->BufferSize = 16;
                p->MinimumBuffers = 4;
                p->MaximumBuffers = 24;
                p->FlushTimer = 1;
                p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
            };
            auto* props = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(buf.data());
            init_props(props);
            ::ControlTraceW(0, sname.c_str(), props, EVENT_TRACE_CONTROL_STOP);
            init_props(props);

            ULONG st = ::StartTraceW(&user_session, sname.c_str(), props);
            if (st == ERROR_SUCCESS) {
                auto enable_prov = [&](const GUID& guid, UCHAR level, ULONGLONG kw, bool kernel_prov) {
                    ULONG est = ::EnableTraceEx2(user_session, &guid, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                                                 level, kw, 0, 0, nullptr);
                    if (est == ERROR_ACCESS_DENIED) {
                        need_elev = true;
                        return false;
                    }
                    if (est != ERROR_SUCCESS && msg.empty()) {
                        msg = "ETW Enable err " + std::to_string(est);
                    }
                    if (est == ERROR_SUCCESS && kernel_prov) k_ok = true;
                    return est == ERROR_SUCCESS;
                };

                if (mask & EtwCat_FileIo) {
                    enable_prov(kKernelFileGuid, TRACE_LEVEL_INFORMATION, 0x1FB0ULL, true);
                }
                if (mask & EtwCat_ThreadModule) {
                    enable_prov(kKernelProcessGuid, TRACE_LEVEL_INFORMATION, 0x60ULL, true);
                }
                if (mask & EtwCat_NetDns) {
                    enable_prov(kKernelNetworkGuid, TRACE_LEVEL_INFORMATION, 0xFFFFFFFFFFFFFFFFULL, true);
                    enable_prov(kDnsClientGuid, TRACE_LEVEL_VERBOSE, 0xFFFFFFFFFFFFFFFFULL, false);
                }

                EVENT_TRACE_LOGFILEW log{};
                log.LoggerName = const_cast<LPWSTR>(sname.c_str());
                log.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
                log.BufferCallback = &Impl::buffer_cb;
                log.EventRecordCallback = &Impl::event_cb;
                log.Context = this;
                user_trace = ::OpenTraceW(&log);
                if (user_trace != INVALID_PROCESSTRACE_HANDLE) {
                    TRACEHANDLE h = user_trace;
                    user_thread = std::thread([h]() mutable { ::ProcessTrace(&h, 1, nullptr, nullptr); });
                    u_ok = true;
                } else {
                    init_props(props);
                    ::ControlTraceW(user_session, sname.c_str(), props, EVENT_TRACE_CONTROL_STOP);
                    user_session = 0;
                    k_ok = false;
                }
            } else if (st == ERROR_ACCESS_DENIED) {
                need_elev = true;
            } else {
                msg = "ETW err " + std::to_string(st);
            }
        }

        std::lock_guard<std::mutex> dlock(data_mutex);
        kernel_active = k_ok;
        user_active = u_ok;
        requires_elevation = need_elev;
        status_message = std::move(msg);
        data_seq++;
    }
};

ProcessEtwMonitor::ProcessEtwMonitor(uint32_t pid) : impl_(std::make_unique<Impl>(pid)) {
    refresh_threads_and_modules();
}

ProcessEtwMonitor::~ProcessEtwMonitor() = default;

uint32_t ProcessEtwMonitor::pid() const noexcept {
    return impl_->pid;
}

void ProcessEtwMonitor::set_enabled_mask(uint32_t mask) {
    if (impl_->enabled_mask.exchange(mask, std::memory_order_acq_rel) != mask) {
        if (mask != 0) {
            impl_->initializing.store(true, std::memory_order_release);
        } else {
            impl_->initializing.store(false, std::memory_order_release);
        }
        {
            std::lock_guard<std::mutex> lk(impl_->ctrl_mutex);
            impl_->ctrl_wanted_mask = mask;
            impl_->ctrl_reconfig_pending = true;
            if (mask & EtwCat_NetDns) {
                impl_->ctrl_refresh_net_pending = true;
            }
            if (mask & (EtwCat_ThreadModule | EtwCat_FileIo)) {
                impl_->ctrl_refresh_tm_pending = true;
            }
        }
        impl_->ctrl_cv.notify_one();
    }
}

void ProcessEtwMonitor::set_data_ready_callback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lk(impl_->cb_mutex);
    impl_->on_data_ready = std::move(cb);
}

uint32_t ProcessEtwMonitor::enabled_mask() const noexcept {
    return impl_->enabled_mask.load(std::memory_order_acquire);
}

void ProcessEtwMonitor::set_paused(bool paused) noexcept {
    impl_->paused.store(paused, std::memory_order_relaxed);
}

bool ProcessEtwMonitor::is_paused() const noexcept {
    return impl_->paused.load(std::memory_order_relaxed);
}

void ProcessEtwMonitor::clear() {
    std::lock_guard<std::mutex> lock(impl_->data_mutex);
    impl_->total_events = 0;
    impl_->data_seq++;
    impl_->file_aggs.clear();
    impl_->file_events.clear();
    impl_->net_flows.clear();
    impl_->dns_events.clear();
}

void ProcessEtwMonitor::refresh_threads_and_modules() {
    {
        std::lock_guard<std::mutex> lk(impl_->ctrl_mutex);
        impl_->ctrl_refresh_tm_pending = true;
        if (impl_->enabled_mask.load(std::memory_order_relaxed) & EtwCat_NetDns) {
            impl_->ctrl_refresh_net_pending = true;
        }
    }
    impl_->ctrl_cv.notify_one();
}

ProcessEtwSnapshot ProcessEtwMonitor::snapshot() const {
    std::lock_guard<std::mutex> lock(impl_->data_mutex);
    ProcessEtwSnapshot s;
    s.enabled_mask = impl_->enabled_mask.load(std::memory_order_relaxed);
    s.kernel_active = impl_->kernel_active;
    s.user_active = impl_->user_active;
    s.initializing = impl_->initializing.load(std::memory_order_acquire);
    s.requires_elevation = impl_->requires_elevation;
    s.status_message = impl_->status_message;
    s.total_events = impl_->total_events;
    s.data_seq = impl_->data_seq;

    auto copy_tail = [](const auto& dq, auto& out, size_t limit) {
        size_t count = std::min(dq.size(), limit);
        out.reserve(count);
        for (auto it = dq.rbegin(); it != dq.rend() && out.size() < count; ++it) {
            out.push_back(*it);
        }
    };

    s.file_aggs.reserve(impl_->file_aggs.size());
    for (const auto& kv : impl_->file_aggs) s.file_aggs.push_back(kv.second);
    std::sort(s.file_aggs.begin(), s.file_aggs.end(), [](const auto& a, const auto& b) {
        return (a.read_bytes + a.write_bytes + a.read_ops + a.write_ops) >
               (b.read_bytes + b.write_bytes + b.read_ops + b.write_ops);
    });
    if (s.file_aggs.size() > kSnapshotAggLimit) s.file_aggs.resize(kSnapshotAggLimit);
    copy_tail(impl_->file_events, s.file_events, kSnapshotEventLimit);

    s.threads.reserve(impl_->threads_map.size());
    for (const auto& kv : impl_->threads_map) s.threads.push_back(kv.second);
    std::sort(s.threads.begin(), s.threads.end(), [](const auto& a, const auto& b) { return a.tid < b.tid; });

    s.modules.reserve(impl_->modules_map.size());
    for (const auto& kv : impl_->modules_map) s.modules.push_back(kv.second);
    std::sort(s.modules.begin(), s.modules.end(), [](const auto& a, const auto& b) { return a.name < b.name; });

    s.net_flows.reserve(impl_->net_flows.size());
    for (const auto& kv : impl_->net_flows) s.net_flows.push_back(kv.second);
    std::sort(s.net_flows.begin(), s.net_flows.end(), [](const auto& a, const auto& b) {
        if ((a.send_bytes + a.recv_bytes) != (b.send_bytes + b.recv_bytes)) {
            return (a.send_bytes + a.recv_bytes) > (b.send_bytes + b.recv_bytes);
        }
        return a.state == "ESTABLISHED" && b.state != "ESTABLISHED";
    });
    if (s.net_flows.size() > kSnapshotAggLimit) s.net_flows.resize(kSnapshotAggLimit);
    copy_tail(impl_->dns_events, s.dns_events, kSnapshotEventLimit);

    return s;
}

} // namespace ktm
