#include "ktm/controllers.hpp"
#include "ktm/i18n.hpp"
#include "ktm/win_utils.hpp"

#include <cstring>
#include <unordered_map>
#include <unordered_set>

#include <Windows.h>
#include <DbgHelp.h>
#include <TlHelp32.h>
#include <WtsApi32.h>
#include <shellapi.h>
#include <wct.h>
#include <taskschd.h>
#include <bluetoothapis.h>
#include <powrprof.h>
#include <powersetting.h>

namespace ktm {

namespace {

Status status_from_last_error(const char* action) {
    DWORD err = ::GetLastError();
    std::string msg = std::string(action) + ": " + win::format_win32_error(err);
    return Status::error(win::map_win32_error(err), err, std::move(msg));
}

DWORD to_win32_priority_class(ProcessPriority p) noexcept {
    switch (p) {
        case ProcessPriority::Idle: return IDLE_PRIORITY_CLASS;
        case ProcessPriority::BelowNormal: return BELOW_NORMAL_PRIORITY_CLASS;
        case ProcessPriority::Normal: return NORMAL_PRIORITY_CLASS;
        case ProcessPriority::AboveNormal: return ABOVE_NORMAL_PRIORITY_CLASS;
        case ProcessPriority::High: return HIGH_PRIORITY_CLASS;
        case ProcessPriority::Realtime: return REALTIME_PRIORITY_CLASS;
        default: return NORMAL_PRIORITY_CLASS;
    }
}

ProcessPriority from_win32_priority_class(DWORD cls) noexcept {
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

const char* wct_object_type_name(WCT_OBJECT_TYPE t) noexcept {
    switch (t) {
        case WctCriticalSectionType: return "CriticalSection";
        case WctSendMessageType: return "SendMessage";
        case WctMutexType: return "Mutex";
        case WctAlpcType: return "ALPC";
        case WctComType: return "COM";
        case WctThreadWaitType: return "ThreadWait";
        case WctProcessWaitType: return "ProcessWait";
        case WctThreadType: return "Thread";
        case WctComActivationType: return "ComActivation";
        case WctUnknownType: return "Unknown";
        case WctSocketIoType: return "SocketIO";
        case WctSmbIoType: return "SmbIO";
        default: return "Other";
    }
}

const char* wct_object_status_name(WCT_OBJECT_STATUS s) noexcept {
    switch (s) {
        case WctStatusNoAccess: return "NoAccess";
        case WctStatusRunning: return "Running";
        case WctStatusBlocked: return "Blocked";
        case WctStatusPidOnly: return "PidOnly";
        case WctStatusPidOnlyRpcss: return "PidOnlyRpcss";
        case WctStatusOwned: return "Owned";
        case WctStatusNotOwned: return "NotOwned";
        case WctStatusAbandoned: return "Abandoned";
        case WctStatusUnknown: return "Unknown";
        case WctStatusError: return "Error";
        default: return "Unknown";
    }
}

using NtSuspendResumeProcessFn = LONG(NTAPI*)(HANDLE);

Status open_process_handle(uint32_t pid, DWORD access, const char* action, win::UniqueHandle& out) {
    out.reset(::OpenProcess(access, FALSE, pid));
    if (!out) {
        return status_from_last_error(action);
    }
    return Status::success();
}

Status suspend_or_resume_process(uint32_t pid, bool suspend) {
    if (pid == 0 || pid == 4) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER,
                             suspend ? "Cannot suspend system process" : "Cannot resume system process");
    }
    static auto fn_suspend = reinterpret_cast<NtSuspendResumeProcessFn>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtSuspendProcess"));
    static auto fn_resume = reinterpret_cast<NtSuspendResumeProcessFn>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtResumeProcess"));
    auto fn = suspend ? fn_suspend : fn_resume;
    if (!fn) {
        return Status::error(ErrorCode::NotSupported, ERROR_NOT_SUPPORTED,
                             suspend ? "NtSuspendProcess unavailable" : "NtResumeProcess unavailable");
    }
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_SUSPEND_RESUME, "OpenProcess(PROCESS_SUSPEND_RESUME)", h); !st.ok()) {
        return st;
    }
    LONG st = fn(h.get());
    if (st < 0) {
        return Status::error(ErrorCode::SystemError, static_cast<uint32_t>(st),
                             suspend ? "NtSuspendProcess failed" : "NtResumeProcess failed");
    }
    return Status::success();
}

Status resolve_valid_hwnd(uint64_t hwnd_val, HWND& out) {
    out = reinterpret_cast<HWND>(static_cast<uintptr_t>(hwnd_val));
    if (!out || !::IsWindow(out)) {
        return Status::error(ErrorCode::NotFound, ERROR_INVALID_WINDOW_HANDLE, "Invalid window handle");
    }
    return Status::success();
}

Status open_service_handle(const std::string& service_name, DWORD access, win::UniqueServiceHandle& out) {
    win::UniqueServiceHandle scm(::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!scm) {
        return status_from_last_error("OpenSCManagerW");
    }
    std::wstring wname = win::utf8_to_wide(service_name);
    out.reset(::OpenServiceW(scm.get(), wname.c_str(), access));
    if (!out) {
        return status_from_last_error("OpenServiceW");
    }
    return Status::success();
}

Status wait_for_service_state(SC_HANDLE svc, DWORD target_state, uint32_t timeout_ms, const char* timeout_msg) {
    const uint64_t deadline = win::now_monotonic_ms() + timeout_ms;
    SERVICE_STATUS_PROCESS ssp{};
    DWORD needed = 0;
    while (::QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)) {
        if (ssp.dwCurrentState == target_state) {
            return Status::success();
        }
        if (win::now_monotonic_ms() >= deadline) {
            return Status::error(ErrorCode::Timeout, ERROR_TIMEOUT, timeout_msg);
        }
        ::Sleep(100);
    }
    return status_from_last_error("QueryServiceStatusEx");
}

} // namespace

// ==================== ProcessController ====================

Status ProcessController::terminate_process(uint32_t pid) {
    if (pid == 0 || pid == 4) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Cannot terminate system process");
    }
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_TERMINATE, "OpenProcess(PROCESS_TERMINATE)", h); !st.ok()) {
        return st;
    }
    if (!::TerminateProcess(h.get(), 1)) {
        return status_from_last_error("TerminateProcess");
    }
    return Status::success();
}

Status ProcessController::terminate_process_tree(uint32_t pid) {
    if (pid == 0 || pid == 4) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Cannot terminate system process tree");
    }
    win::UniqueHandle snap(::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snap) {
        return status_from_last_error("CreateToolhelp32Snapshot");
    }

    std::unordered_map<uint32_t, std::vector<uint32_t>> children_map;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (::Process32FirstW(snap.get(), &pe)) {
        do {
            children_map[pe.th32ParentProcessID].push_back(pe.th32ProcessID);
        } while (::Process32NextW(snap.get(), &pe));
    }

    // Helper to query process creation time (100ns FILETIME) to prevent PID-reuse mis-attachment.
    auto query_create_time = [](uint32_t target_pid) -> uint64_t {
        win::UniqueHandle hp(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, target_pid));
        if (!hp) return 0;
        FILETIME ct{}, et{}, kt{}, ut{};
        if (!::GetProcessTimes(hp.get(), &ct, &et, &kt, &ut)) return 0;
        return (static_cast<uint64_t>(ct.dwHighDateTime) << 32) | ct.dwLowDateTime;
    };

    const uint32_t self_pid = ::GetCurrentProcessId();
    // BFS to collect entire subtree (verifying parent_ct <= child_ct against PID reuse), then terminate bottom-up
    std::vector<uint32_t> order;
    std::unordered_set<uint32_t> visited;
    std::unordered_map<uint32_t, uint64_t> create_times;
    create_times[pid] = query_create_time(pid);
    order.push_back(pid);
    visited.insert(pid);
    for (std::size_t i = 0; i < order.size(); ++i) {
        const uint32_t parent_pid = order[i];
        const uint64_t parent_ct = create_times[parent_pid];
        auto it = children_map.find(parent_pid);
        if (it != children_map.end()) {
            for (uint32_t child : it->second) {
                if (child == 0 || child == 4 || child == self_pid) continue;
                const uint64_t child_ct = query_create_time(child);
                if (parent_ct != 0 && child_ct != 0 && child_ct < parent_ct) {
                    continue; // Parent PID was reused; this child belongs to an older exited parent
                }
                if (visited.insert(child).second) {
                    create_times[child] = child_ct;
                    order.push_back(child);
                }
            }
        }
    }

    Status final_status = Status::success();
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        if (*it == self_pid) continue;
        Status st = terminate_process(*it);
        if (!st.ok() && *it == pid) {
            final_status = st;
        }
    }
    return final_status;
}

Status ProcessController::suspend_process(uint32_t pid) {
    return suspend_or_resume_process(pid, true);
}

Status ProcessController::resume_process(uint32_t pid) {
    return suspend_or_resume_process(pid, false);
}

Result<uint32_t> ProcessController::restart_process(uint32_t pid) {
    if (pid == 0 || pid == 4) {
        return Result<uint32_t>::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Cannot restart system process");
    }
    wchar_t path_buf[1024]{};
    DWORD path_len = 1024;
    {
        win::UniqueHandle hq(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        if (!hq || !::QueryFullProcessImageNameW(hq.get(), 0, path_buf, &path_len) || path_len == 0) {
            auto st = status_from_last_error("QueryFullProcessImageNameW");
            return Result<uint32_t>{std::move(st), 0};
        }
    }
    Status term = terminate_process(pid);
    if (!term.ok()) {
        return Result<uint32_t>{std::move(term), 0};
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + std::wstring(path_buf, path_len) + L"\"";
    if (!::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        auto st = status_from_last_error("CreateProcessW(restart)");
        return Result<uint32_t>{std::move(st), 0};
    }
    uint32_t new_pid = pi.dwProcessId;
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return Result<uint32_t>::success(new_pid);
}

Status ProcessController::switch_to_window(uint64_t hwnd_val) {
    HWND hwnd = nullptr;
    if (Status st = resolve_valid_hwnd(hwnd_val, hwnd); !st.ok()) return st;
    if (::IsIconic(hwnd)) {
        ::ShowWindow(hwnd, SW_RESTORE);
    }
    ::SetForegroundWindow(hwnd);
    return Status::success();
}

Status ProcessController::bring_to_front(uint64_t hwnd_val) {
    HWND hwnd = nullptr;
    if (Status st = resolve_valid_hwnd(hwnd_val, hwnd); !st.ok()) return st;
    ::BringWindowToTop(hwnd);
    ::SetForegroundWindow(hwnd);
    return Status::success();
}

Status ProcessController::maximize_window(uint64_t hwnd_val) {
    HWND hwnd = nullptr;
    if (Status st = resolve_valid_hwnd(hwnd_val, hwnd); !st.ok()) return st;
    ::ShowWindowAsync(hwnd, SW_MAXIMIZE);
    return Status::success();
}

Status ProcessController::minimize_window(uint64_t hwnd_val) {
    HWND hwnd = nullptr;
    if (Status st = resolve_valid_hwnd(hwnd_val, hwnd); !st.ok()) return st;
    ::ShowWindowAsync(hwnd, SW_MINIMIZE);
    return Status::success();
}

Status ProcessController::close_window(uint64_t hwnd_val) {
    HWND hwnd = nullptr;
    if (Status st = resolve_valid_hwnd(hwnd_val, hwnd); !st.ok()) return st;
    if (!::PostMessageW(hwnd, WM_CLOSE, 0, 0)) {
        return status_from_last_error("PostMessageW(WM_CLOSE)");
    }
    return Status::success();
}

Status ProcessController::set_priority(uint32_t pid, ProcessPriority priority) {
    if (priority == ProcessPriority::Unknown) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Invalid priority");
    }
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_SET_INFORMATION, "OpenProcess(PROCESS_SET_INFORMATION)", h); !st.ok()) {
        return st;
    }
    if (!::SetPriorityClass(h.get(), to_win32_priority_class(priority))) {
        return status_from_last_error("SetPriorityClass");
    }
    return Status::success();
}

Result<ProcessPriority> ProcessController::get_priority(uint32_t pid) {
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_QUERY_LIMITED_INFORMATION, "OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)", h); !st.ok()) {
        return Result<ProcessPriority>{std::move(st), ProcessPriority::Unknown};
    }
    DWORD cls = ::GetPriorityClass(h.get());
    if (cls == 0) {
        return Result<ProcessPriority>{status_from_last_error("GetPriorityClass"), ProcessPriority::Unknown};
    }
    return Result<ProcessPriority>::success(from_win32_priority_class(cls));
}

Status ProcessController::set_io_priority(uint32_t pid, ProcessIoPriority priority) {
    if (priority == ProcessIoPriority::Unknown) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Invalid I/O priority");
    }
    using NtSetInfoProcFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG);
    static const auto fn = reinterpret_cast<NtSetInfoProcFn>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtSetInformationProcess"));
    if (!fn) {
        return Status::error(ErrorCode::NotSupported, ERROR_PROC_NOT_FOUND, "NtSetInformationProcess unavailable");
    }
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_SET_INFORMATION, "OpenProcess(PROCESS_SET_INFORMATION)", h); !st.ok()) {
        return st;
    }
    ULONG io_val = static_cast<ULONG>(priority);
    constexpr ULONG kProcessIoPriority = 33;
    const LONG nt = fn(h.get(), kProcessIoPriority, &io_val, sizeof(io_val));
    if (nt < 0) {
        return Status::error(
            (nt == static_cast<LONG>(0xC0000022L) || nt == static_cast<LONG>(0xC0000061L))
                ? ErrorCode::AccessDenied
                : ErrorCode::SystemError,
            static_cast<uint32_t>(nt),
            "NtSetInformationProcess(ProcessIoPriority)");
    }
    return Status::success();
}

Result<ProcessIoPriority> ProcessController::get_io_priority(uint32_t pid) {
    using NtQueryInfoProcFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static const auto fn = reinterpret_cast<NtQueryInfoProcFn>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    if (!fn) {
        return Result<ProcessIoPriority>{
            Status::error(ErrorCode::NotSupported, ERROR_PROC_NOT_FOUND, "NtQueryInformationProcess unavailable"),
            ProcessIoPriority::Unknown};
    }
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_QUERY_LIMITED_INFORMATION, "OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)", h); !st.ok()) {
        return Result<ProcessIoPriority>{std::move(st), ProcessIoPriority::Unknown};
    }
    ULONG io_val = 2;
    ULONG ret_len = 0;
    constexpr ULONG kProcessIoPriority = 33;
    const LONG nt = fn(h.get(), kProcessIoPriority, &io_val, sizeof(io_val), &ret_len);
    if (nt < 0 || io_val > 3) {
        return Result<ProcessIoPriority>{
            Status::error(ErrorCode::SystemError, static_cast<uint32_t>(nt), "NtQueryInformationProcess(ProcessIoPriority)"),
            ProcessIoPriority::Unknown};
    }
    return Result<ProcessIoPriority>::success(static_cast<ProcessIoPriority>(io_val));
}

Status ProcessController::set_memory_priority(uint32_t pid, uint32_t memory_priority) {
    if (memory_priority < MEMORY_PRIORITY_VERY_LOW || memory_priority > MEMORY_PRIORITY_NORMAL) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Invalid memory priority");
    }
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_SET_INFORMATION, "OpenProcess(PROCESS_SET_INFORMATION)", h); !st.ok()) {
        return st;
    }
    MEMORY_PRIORITY_INFORMATION mpi{};
    mpi.MemoryPriority = memory_priority;
    if (!::SetProcessInformation(h.get(), ProcessMemoryPriority, &mpi, sizeof(mpi))) {
        return status_from_last_error("SetProcessInformation(ProcessMemoryPriority)");
    }
    return Status::success();
}

Result<uint32_t> ProcessController::get_memory_priority(uint32_t pid) {
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_QUERY_LIMITED_INFORMATION, "OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)", h); !st.ok()) {
        return Result<uint32_t>{std::move(st), 0};
    }
    MEMORY_PRIORITY_INFORMATION mpi{};
    if (!::GetProcessInformation(h.get(), ProcessMemoryPriority, &mpi, sizeof(mpi))) {
        return Result<uint32_t>{status_from_last_error("GetProcessInformation(ProcessMemoryPriority)"), 0};
    }
    return Result<uint32_t>::success(static_cast<uint32_t>(mpi.MemoryPriority));
}

Status ProcessController::set_affinity(uint32_t pid, uint64_t affinity_mask) {
    if (affinity_mask == 0) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Affinity mask cannot be zero");
    }
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_SET_INFORMATION, "OpenProcess(PROCESS_SET_INFORMATION)", h); !st.ok()) {
        return st;
    }
    if (!::SetProcessAffinityMask(h.get(), static_cast<DWORD_PTR>(affinity_mask))) {
        return status_from_last_error("SetProcessAffinityMask");
    }
    return Status::success();
}

Result<AffinityInfo> ProcessController::get_affinity(uint32_t pid) {
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_QUERY_LIMITED_INFORMATION, "OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)", h); !st.ok()) {
        return Result<AffinityInfo>{std::move(st), {}};
    }
    DWORD_PTR proc_mask = 0;
    DWORD_PTR sys_mask = 0;
    if (!::GetProcessAffinityMask(h.get(), &proc_mask, &sys_mask)) {
        return Result<AffinityInfo>{status_from_last_error("GetProcessAffinityMask"), {}};
    }
    return Result<AffinityInfo>::success(AffinityInfo{
        static_cast<uint64_t>(proc_mask),
        static_cast<uint64_t>(sys_mask)});
}

Status ProcessController::set_efficiency_mode(uint32_t pid, bool enable) {
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_SET_INFORMATION, "OpenProcess(PROCESS_SET_INFORMATION)", h); !st.ok()) {
        return st;
    }

    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    // Per Win32 docs: ControlMask=0, StateMask=0 restores OS default power throttling
    // (ControlMask=EXECUTION_SPEED with StateMask=0 would force HighQoS permanently).
    state.ControlMask = enable ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;
    state.StateMask = enable ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;

    if (!::SetProcessInformation(h.get(), ProcessPowerThrottling, &state, sizeof(state))) {
        return status_from_last_error("SetProcessInformation(ProcessPowerThrottling)");
    }

    // Match Windows 11 Task Manager behavior: pair Efficiency Mode with Idle / Normal priority
    ::SetPriorityClass(h.get(), enable ? IDLE_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
    return Status::success();
}

Status ProcessController::set_uac_virtualization(uint32_t pid, bool enable) {
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_QUERY_LIMITED_INFORMATION, "OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)", h); !st.ok()) {
        return st;
    }
    HANDLE raw_token = nullptr;
    if (!::OpenProcessToken(h.get(), TOKEN_QUERY | TOKEN_ADJUST_DEFAULT, &raw_token)) {
        return status_from_last_error("OpenProcessToken");
    }
    win::UniqueHandle token(raw_token);
    DWORD virt = enable ? 1u : 0u;
    if (!::SetTokenInformation(token.get(), TokenVirtualizationEnabled, &virt, sizeof(virt))) {
        return status_from_last_error("SetTokenInformation(TokenVirtualizationEnabled)");
    }
    return Status::success();
}

Result<bool> ProcessController::get_efficiency_mode(uint32_t pid) {
    win::UniqueHandle h;
    if (Status st = open_process_handle(pid, PROCESS_QUERY_LIMITED_INFORMATION, "OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)", h); !st.ok()) {
        return Result<bool>{std::move(st), false};
    }
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    if (!::GetProcessInformation(h.get(), ProcessPowerThrottling, &state, sizeof(state))) {
        return Result<bool>{status_from_last_error("GetProcessInformation(ProcessPowerThrottling)"), false};
    }
    bool enabled = ((state.ControlMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0) &&
                   ((state.StateMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0);
    return Result<bool>::success(enabled);
}

Status ProcessController::create_memory_dump(uint32_t pid, const std::string& output_path, bool full_memory) {
    if (output_path.empty()) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Output path is empty");
    }
    const DWORD desired_access = full_memory
        ? (PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_DUP_HANDLE)
        : (PROCESS_QUERY_INFORMATION | PROCESS_VM_READ);
    win::UniqueHandle hproc(::OpenProcess(desired_access, FALSE, pid));
    if (!hproc && full_memory) {
        // Fallback without PROCESS_DUP_HANDLE if restricted (MiniDumpWriteDump will still capture memory)
        hproc.reset(::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid));
    }
    if (!hproc) {
        return status_from_last_error("OpenProcess(PROCESS_QUERY_INFORMATION|PROCESS_VM_READ)");
    }

    std::wstring wpath = win::utf8_to_wide(output_path);
    win::UniqueHandle hfile(::CreateFileW(
        wpath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!hfile) {
        return status_from_last_error("CreateFileW");
    }

    MINIDUMP_TYPE dump_type = full_memory
                                  ? static_cast<MINIDUMP_TYPE>(MiniDumpWithFullMemory | MiniDumpWithHandleData | MiniDumpWithThreadInfo)
                                  : MiniDumpNormal;

    if (!::MiniDumpWriteDump(hproc.get(), pid, hfile.get(), dump_type, nullptr, nullptr, nullptr)) {
        // MiniDumpWriteDump sets an HRESULT as LastError; convert FACILITY_WIN32 HRESULT to Win32 code.
        const DWORD raw_err = ::GetLastError();
        const DWORD win32_err = ((raw_err & 0xFFFF0000u) == 0x80070000u) ? (raw_err & 0xFFFFu) : raw_err;
        hfile.reset();
        ::DeleteFileW(wpath.c_str());
        return Status::error(win::map_win32_error(win32_err), win32_err,
                             "MiniDumpWriteDump: " + win::format_win32_error(win32_err));
    }
    return Status::success();
}

Result<std::vector<ThreadWaitChain>> ProcessController::analyze_wait_chain(uint32_t pid) {
    HWCT wct = ::OpenThreadWaitChainSession(0, nullptr);
    if (!wct) {
        auto st = status_from_last_error("OpenThreadWaitChainSession");
        return Result<std::vector<ThreadWaitChain>>{std::move(st), {}};
    }

    win::UniqueHandle snap(::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    if (!snap) {
        ::CloseThreadWaitChainSession(wct);
        auto st = status_from_last_error("CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD)");
        return Result<std::vector<ThreadWaitChain>>{std::move(st), {}};
    }

    std::vector<ThreadWaitChain> chains;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (::Thread32First(snap.get(), &te)) {
        do {
            if (te.th32OwnerProcessID != pid) {
                continue;
            }
            WAITCHAIN_NODE_INFO nodes[WCT_MAX_NODE_COUNT]{};
            DWORD node_count = WCT_MAX_NODE_COUNT;
            BOOL is_cycle = FALSE;
            if (::GetThreadWaitChain(wct, 0, WCTP_GETINFO_ALL_FLAGS, te.th32ThreadID, &node_count, nodes, &is_cycle)) {
                ThreadWaitChain chain;
                chain.root_thread_id = te.th32ThreadID;
                chain.is_deadlock = (is_cycle != FALSE);
                const DWORD safe_count = std::min<DWORD>(node_count, WCT_MAX_NODE_COUNT);
                for (DWORD i = 0; i < safe_count; ++i) {
                    WaitChainNode n;
                    n.object_type = wct_object_type_name(nodes[i].ObjectType);
                    n.status = wct_object_status_name(nodes[i].ObjectStatus);
                    if (nodes[i].ObjectType == WctThreadType) {
                        n.process_id = nodes[i].ThreadObject.ProcessId;
                        n.thread_id = nodes[i].ThreadObject.ThreadId;
                    } else if (nodes[i].LockObject.ObjectName[0] != L'\0') {
                        n.object_name = win::wide_to_utf8(nodes[i].LockObject.ObjectName);
                    }
                    chain.nodes.push_back(std::move(n));
                }
                chains.push_back(std::move(chain));
            }
        } while (::Thread32Next(snap.get(), &te));
    }

    ::CloseThreadWaitChainSession(wct);
    return Result<std::vector<ThreadWaitChain>>::success(std::move(chains));
}

Status ProcessController::open_file_location(const std::string& path) {
    if (path.empty()) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Path is empty");
    }
    std::wstring args = L"/select,\"" + win::utf8_to_wide(path) + L"\"";
    HINSTANCE res = ::ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<intptr_t>(res) <= 32) {
        return Status::error(ErrorCode::SystemError, static_cast<uint32_t>(reinterpret_cast<intptr_t>(res)),
                             "ShellExecuteW(explorer.exe) failed");
    }
    return Status::success();
}

Status ProcessController::show_file_properties(const std::string& path) {
    if (path.empty()) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Path is empty");
    }
    std::wstring wpath = win::utf8_to_wide(path);
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST;
    sei.lpVerb = L"properties";
    sei.lpFile = wpath.c_str();
    sei.nShow = SW_SHOW;
    if (!::ShellExecuteExW(&sei)) {
        return status_from_last_error("ShellExecuteExW(properties)");
    }
    return Status::success();
}

// ==================== ServiceController ====================

Status ServiceController::start_service(const std::string& service_name, uint32_t timeout_ms) {
    win::UniqueServiceHandle svc;
    if (Status st = open_service_handle(service_name, SERVICE_START | SERVICE_QUERY_STATUS, svc); !st.ok()) {
        return st;
    }
    if (!::StartServiceW(svc.get(), 0, nullptr)) {
        DWORD err = ::GetLastError();
        if (err == ERROR_SERVICE_ALREADY_RUNNING) {
            return Status::success();
        }
        return Status::error(win::map_win32_error(err), err, "StartServiceW: " + win::format_win32_error(err));
    }
    return wait_for_service_state(svc.get(), SERVICE_RUNNING, timeout_ms, "Timed out waiting for service to start");
}

Status ServiceController::stop_service(const std::string& service_name, uint32_t timeout_ms) {
    win::UniqueServiceHandle svc;
    if (Status st = open_service_handle(service_name, SERVICE_STOP | SERVICE_QUERY_STATUS, svc); !st.ok()) {
        return st;
    }
    SERVICE_STATUS ss{};
    if (!::ControlService(svc.get(), SERVICE_CONTROL_STOP, &ss)) {
        DWORD err = ::GetLastError();
        if (err == ERROR_SERVICE_NOT_ACTIVE) {
            return Status::success();
        }
        return Status::error(win::map_win32_error(err), err, "ControlService(STOP): " + win::format_win32_error(err));
    }
    return wait_for_service_state(svc.get(), SERVICE_STOPPED, timeout_ms, "Timed out waiting for service to stop");
}

Status ServiceController::restart_service(const std::string& service_name, uint32_t timeout_ms) {
    Status stop_st = stop_service(service_name, timeout_ms / 2);
    if (!stop_st.ok()) {
        return stop_st;
    }
    return start_service(service_name, timeout_ms / 2);
}

Status ServiceController::set_startup_type(const std::string& service_name, ServiceStartupType type) {
    win::UniqueServiceHandle svc;
    if (Status st = open_service_handle(service_name, SERVICE_CHANGE_CONFIG, svc); !st.ok()) {
        return st;
    }
    DWORD start_type = SERVICE_DEMAND_START;
    BOOL delayed = FALSE;
    switch (type) {
        case ServiceStartupType::Automatic:        start_type = SERVICE_AUTO_START; delayed = FALSE; break;
        case ServiceStartupType::AutomaticDelayed: start_type = SERVICE_AUTO_START; delayed = TRUE;  break;
        case ServiceStartupType::Manual:           start_type = SERVICE_DEMAND_START; delayed = FALSE; break;
        case ServiceStartupType::Disabled:         start_type = SERVICE_DISABLED; delayed = FALSE; break;
    }
    if (!::ChangeServiceConfigW(svc.get(), SERVICE_NO_CHANGE, start_type, SERVICE_NO_CHANGE,
                                nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr)) {
        return status_from_last_error("ChangeServiceConfigW");
    }
    if (start_type == SERVICE_AUTO_START) {
        SERVICE_DELAYED_AUTO_START_INFO info{};
        info.fDelayedAutostart = delayed;
        ::ChangeServiceConfig2W(svc.get(), SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &info);
    }
    return Status::success();
}

// ==================== StartupController ====================

Status StartupController::set_startup_enabled(const StartupAppInfo& item, bool enable) {
    HKEY root = HKEY_CURRENT_USER;
    const wchar_t* subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";

    switch (item.source) {
        case StartupSource::RegistryCurrentUser:
            root = HKEY_CURRENT_USER;
            subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
            break;
        case StartupSource::RegistryLocalMachine:
            root = HKEY_LOCAL_MACHINE;
            subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
            break;
        case StartupSource::RegistryLocalMachineWow64:
            root = HKEY_LOCAL_MACHINE;
            subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run32";
            break;
        case StartupSource::StartupFolderCurrentUser:
            root = HKEY_CURRENT_USER;
            subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder";
            break;
        case StartupSource::StartupFolderCommon:
            root = HKEY_LOCAL_MACHINE;
            subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder";
            break;
        case StartupSource::PackagedApp: {
            std::wstring sub =
                L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\SystemAppData\\" +
                win::utf8_to_wide(item.registry_value_name);
            win::UniqueRegKey uwp_key;
            LONG uwp_rc = ::RegOpenKeyExW(HKEY_CURRENT_USER, sub.c_str(), 0, KEY_SET_VALUE, uwp_key.put());
            if (uwp_rc != ERROR_SUCCESS) {
                return Status::error(win::map_win32_error(static_cast<DWORD>(uwp_rc)), static_cast<DWORD>(uwp_rc),
                                     "RegOpenKeyExW(UWP Startup): " + win::format_win32_error(static_cast<DWORD>(uwp_rc)));
            }
            DWORD state = enable ? 2u : 1u; // 2=Enabled, 1=DisabledByUser
            uwp_rc = ::RegSetValueExW(uwp_key.get(), L"State", 0, REG_DWORD,
                                      reinterpret_cast<const BYTE*>(&state), sizeof(state));
            if (uwp_rc != ERROR_SUCCESS) {
                return Status::error(win::map_win32_error(static_cast<DWORD>(uwp_rc)), static_cast<DWORD>(uwp_rc),
                                     "RegSetValueExW(UWP Startup): " + win::format_win32_error(static_cast<DWORD>(uwp_rc)));
            }
            return Status::success();
        }
        case StartupSource::ScheduledTask: {
            HRESULT hr_co = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const bool need_uninit = (hr_co == S_OK || hr_co == S_FALSE);
            auto cleanup_co = [&]() {
                if (need_uninit) ::CoUninitialize();
            };

            ITaskService* svc = nullptr;
            HRESULT hr = ::CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                            IID_ITaskService, reinterpret_cast<void**>(&svc));
            if (FAILED(hr) || !svc) {
                cleanup_co();
                return Status::error(ErrorCode::SystemError, static_cast<DWORD>(hr), KTMT("Unable to connect to Task Scheduler service"));
            }
            VARIANT empty;
            ::VariantInit(&empty);
            hr = svc->Connect(empty, empty, empty, empty);
            if (FAILED(hr)) {
                svc->Release();
                cleanup_co();
                return Status::error(ErrorCode::SystemError, static_cast<DWORD>(hr), KTMT("Failed to connect to Task Scheduler"));
            }

            std::wstring full_path = win::utf8_to_wide(item.registry_value_name);
            size_t slash = full_path.find_last_of(L'\\');
            std::wstring folder_path = (slash == std::wstring::npos || slash == 0) ? L"\\" : full_path.substr(0, slash);
            std::wstring task_name = (slash == std::wstring::npos) ? full_path : full_path.substr(slash + 1);

            ITaskFolder* folder = nullptr;
            BSTR bfolder = ::SysAllocString(folder_path.c_str());
            hr = bfolder ? svc->GetFolder(bfolder, &folder) : E_OUTOFMEMORY;
            if (bfolder) ::SysFreeString(bfolder);
            if (FAILED(hr) || !folder) {
                svc->Release();
                cleanup_co();
                return Status::error(ErrorCode::NotFound, static_cast<DWORD>(hr), KTMT("Scheduled task folder not found"));
            }

            IRegisteredTask* task = nullptr;
            BSTR btask = ::SysAllocString(task_name.c_str());
            hr = btask ? folder->GetTask(btask, &task) : E_OUTOFMEMORY;
            if (btask) ::SysFreeString(btask);
            if (FAILED(hr) || !task) {
                folder->Release();
                svc->Release();
                cleanup_co();
                return Status::error(ErrorCode::NotFound, static_cast<DWORD>(hr), KTMT("Scheduled task not found"));
            }

            hr = task->put_Enabled(enable ? VARIANT_TRUE : VARIANT_FALSE);
            task->Release();
            folder->Release();
            svc->Release();
            cleanup_co();

            if (FAILED(hr)) {
                DWORD werr = (HRESULT_FACILITY(hr) == FACILITY_WIN32) ? HRESULT_CODE(hr) : static_cast<DWORD>(hr);
                return Status::error(win::map_win32_error(werr), werr,
                                     KTMT("Failed to update scheduled task state (administrator privileges may be required)"));
            }
            return Status::success();
        }
        case StartupSource::AutoStartService:
        case StartupSource::BootDriver: {
            if (!item.can_toggle) {
                return Status::error(ErrorCode::NotSupported, ERROR_NOT_SUPPORTED,
                                     KTMT("Core boot / system drivers cannot be disabled here"));
            }
            return ServiceController::set_startup_type(
                item.registry_value_name,
                enable ? ServiceStartupType::Automatic : ServiceStartupType::Disabled);
        }
        default:
            return Status::error(ErrorCode::NotSupported, ERROR_NOT_SUPPORTED, KTMT("This startup item type does not support toggling enabled/disabled state"));
    }

    win::UniqueRegKey key;
    LONG rc = ::RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, key.put(), nullptr);
    if (rc != ERROR_SUCCESS) {
        return Status::error(win::map_win32_error(static_cast<DWORD>(rc)), static_cast<DWORD>(rc),
                             "RegCreateKeyExW: " + win::format_win32_error(static_cast<DWORD>(rc)));
    }

    uint8_t data[12]{};
    data[0] = enable ? 0x02 : 0x03;
    if (!enable) {
        // Store current FILETIME in bytes 4..11 when disabled (matching Windows Task Manager)
        FILETIME ft{};
        ::GetSystemTimeAsFileTime(&ft);
        std::memcpy(data + 4, &ft, sizeof(ft));
    }

    std::wstring wval = win::utf8_to_wide(item.registry_value_name);
    rc = ::RegSetValueExW(key.get(), wval.c_str(), 0, REG_BINARY, data, sizeof(data));
    if (rc != ERROR_SUCCESS) {
        return Status::error(win::map_win32_error(static_cast<DWORD>(rc)), static_cast<DWORD>(rc),
                             "RegSetValueExW: " + win::format_win32_error(static_cast<DWORD>(rc)));
    }
    return Status::success();
}

// ==================== UserController ====================

Status UserController::disconnect_session(uint32_t session_id) {
    if (!::WTSDisconnectSession(WTS_CURRENT_SERVER_HANDLE, session_id, FALSE)) {
        return status_from_last_error("WTSDisconnectSession");
    }
    return Status::success();
}

Status UserController::logoff_session(uint32_t session_id) {
    if (!::WTSLogoffSession(WTS_CURRENT_SERVER_HANDLE, session_id, FALSE)) {
        return status_from_last_error("WTSLogoffSession");
    }
    return Status::success();
}

// ==================== SystemController ====================

namespace {
SystemController::ElevatedPrivilegeLauncher g_elevated_launcher = nullptr;

struct RevertOnExit {
    bool active = false;
    ~RevertOnExit() {
        if (active) {
            ::RevertToSelf();
        }
    }
};

std::wstring build_writable_cmdline(const std::wstring& wfile, const std::wstring& wargs) {
    std::wstring trimmed = wfile;
    while (!trimmed.empty() && trimmed.front() == L' ') trimmed.erase(trimmed.begin());
    while (!trimmed.empty() && trimmed.back() == L' ') trimmed.pop_back();
    if (trimmed.empty()) return {};

    std::wstring cmdline;
    if (!wargs.empty()) {
        if (trimmed.front() != L'"' && trimmed.find(L' ') != std::wstring::npos) {
            cmdline = L"\"" + trimmed + L"\" " + wargs;
        } else {
            cmdline = trimmed + L" " + wargs;
        }
    } else {
        if (trimmed.front() != L'"' && trimmed.find(L' ') != std::wstring::npos &&
            ::GetFileAttributesW(trimmed.c_str()) != INVALID_FILE_ATTRIBUTES) {
            cmdline = L"\"" + trimmed + L"\"";
        } else {
            cmdline = trimmed;
        }
    }
    return cmdline;
}

void split_shell_file_and_params(
    const std::wstring& raw,
    std::wstring& out_file,
    std::wstring& out_params) {
    out_file = raw;
    out_params.clear();
    while (!out_file.empty() && out_file.front() == L' ') out_file.erase(out_file.begin());
    if (out_file.empty()) return;

    // Don't split URLs or existing paths containing spaces
    if (out_file.find(L"://") != std::wstring::npos ||
        ::GetFileAttributesW(out_file.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }

    if (out_file.front() == L'"') {
        auto end_q = out_file.find(L'"', 1);
        if (end_q != std::wstring::npos) {
            std::wstring exe = out_file.substr(1, end_q - 1);
            std::wstring rest = out_file.substr(end_q + 1);
            while (!rest.empty() && rest.front() == L' ') rest.erase(rest.begin());
            out_file = std::move(exe);
            out_params = std::move(rest);
        }
        return;
    }

    auto sp = out_file.find(L' ');
    if (sp != std::wstring::npos) {
        std::wstring exe = out_file.substr(0, sp);
        std::wstring rest = out_file.substr(sp + 1);
        while (!rest.empty() && rest.front() == L' ') rest.erase(rest.begin());
        out_file = std::move(exe);
        out_params = std::move(rest);
    }
}

Status enable_current_privilege(LPCWSTR privilege_name) {
    HANDLE raw_tok = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &raw_tok)) {
        return status_from_last_error("OpenProcessToken");
    }
    win::UniqueHandle tok(raw_tok);

    LUID luid{};
    if (!::LookupPrivilegeValueW(nullptr, privilege_name, &luid)) {
        return status_from_last_error("LookupPrivilegeValueW");
    }

    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    if (!::AdjustTokenPrivileges(tok.get(), FALSE, &tp, sizeof(tp), nullptr, nullptr)) {
        return status_from_last_error("AdjustTokenPrivileges");
    }
    const DWORD err = ::GetLastError();
    if (err != ERROR_SUCCESS) {
        return Status::error(win::map_win32_error(err), err,
                             "AdjustTokenPrivileges: " + win::format_win32_error(err));
    }
    return Status::success();
}

DWORD find_winlogon_pid() {
    DWORD cur_session = 0;
    const BOOL has_cur_session = ::ProcessIdToSessionId(::GetCurrentProcessId(), &cur_session);

    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return 0;
    }
    win::UniqueHandle hsnap(snap);

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD fallback_pid = 0;
    if (::Process32FirstW(hsnap.get(), &pe)) {
        do {
            if (::_wcsicmp(pe.szExeFile, L"winlogon.exe") == 0) {
                DWORD pid_session = 0;
                if (has_cur_session && ::ProcessIdToSessionId(pe.th32ProcessID, &pid_session) &&
                    pid_session == cur_session) {
                    return pe.th32ProcessID;
                }
                if (fallback_pid == 0) {
                    fallback_pid = pe.th32ProcessID;
                }
            }
        } while (::Process32NextW(hsnap.get(), &pe));
    }
    return fallback_pid;
}

Result<DWORD> start_trusted_installer_service() {
    SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        const DWORD err = ::GetLastError();
        return Result<DWORD>::error(win::map_win32_error(err), err,
                                    "OpenSCManagerW: " + win::format_win32_error(err));
    }
    SC_HANDLE svc = ::OpenServiceW(scm, L"TrustedInstaller", SERVICE_START | SERVICE_QUERY_STATUS);
    if (!svc) {
        const DWORD err = ::GetLastError();
        ::CloseServiceHandle(scm);
        return Result<DWORD>::error(win::map_win32_error(err), err,
                                    "OpenServiceW(TrustedInstaller): " + win::format_win32_error(err));
    }

    SERVICE_STATUS_PROCESS ssp{};
    DWORD bytes_needed = 0;
    if (::QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO,
                               reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytes_needed) &&
        ssp.dwCurrentState == SERVICE_RUNNING && ssp.dwProcessId != 0) {
        ::CloseServiceHandle(svc);
        ::CloseServiceHandle(scm);
        return Result<DWORD>::success(ssp.dwProcessId);
    }

    if (!::StartServiceW(svc, 0, nullptr)) {
        const DWORD err = ::GetLastError();
        if (err != ERROR_SERVICE_ALREADY_RUNNING) {
            ::CloseServiceHandle(svc);
            ::CloseServiceHandle(scm);
            return Result<DWORD>::error(win::map_win32_error(err), err,
                                        "StartServiceW(TrustedInstaller): " + win::format_win32_error(err));
        }
    }

    DWORD pid = 0;
    DWORD last_err = ERROR_TIMEOUT;
    for (int i = 0; i < 25; ++i) {
        if (::QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO,
                                   reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytes_needed)) {
            if (ssp.dwCurrentState == SERVICE_RUNNING && ssp.dwProcessId != 0) {
                pid = ssp.dwProcessId;
                break;
            }
        } else {
            last_err = ::GetLastError();
        }
        ::Sleep(200);
    }

    ::CloseServiceHandle(svc);
    ::CloseServiceHandle(scm);
    if (pid == 0) {
        return Result<DWORD>::error(win::map_win32_error(last_err), last_err,
                                    KTMT("Timed out waiting for TrustedInstaller service to start"));
    }
    return Result<DWORD>::success(pid);
}

Status launch_system_or_trusted_installer(
    const std::wstring& wfile,
    const std::wstring& wargs,
    RunPrivilegeLevel level) {
    if (!win::is_process_elevated()) {
        return Status::error(ErrorCode::AccessDenied, ERROR_ACCESS_DENIED,
                             KTMT("Task Manager is not running as administrator; cannot create task as SYSTEM / TrustedInstaller"));
    }

    if (auto st = enable_current_privilege(SE_DEBUG_NAME); !st.ok()) {
        return st;
    }
    if (auto st = enable_current_privilege(SE_IMPERSONATE_NAME); !st.ok()) {
        return st;
    }

    const DWORD winlogon_pid = find_winlogon_pid();
    if (winlogon_pid == 0) {
        return Status::error(ErrorCode::NotFound, ERROR_NOT_FOUND, KTMT("winlogon.exe process not found"));
    }

    win::UniqueHandle h_winlogon(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, winlogon_pid));
    if (!h_winlogon) {
        return status_from_last_error("OpenProcess(winlogon.exe)");
    }

    HANDLE raw_sys_tok = nullptr;
    if (!::OpenProcessToken(h_winlogon.get(), TOKEN_DUPLICATE | TOKEN_QUERY, &raw_sys_tok)) {
        return status_from_last_error("OpenProcessToken(winlogon.exe)");
    }
    win::UniqueHandle h_sys_tok(raw_sys_tok);

    HANDLE raw_sys_imp = nullptr;
    if (!::DuplicateTokenEx(h_sys_tok.get(), MAXIMUM_ALLOWED, nullptr,
                            SecurityImpersonation, TokenImpersonation, &raw_sys_imp)) {
        return status_from_last_error("DuplicateTokenEx(SYSTEM Impersonation)");
    }
    win::UniqueHandle h_sys_imp(raw_sys_imp);

    RevertOnExit revert_guard;
    if (!::ImpersonateLoggedOnUser(h_sys_imp.get())) {
        return status_from_last_error("ImpersonateLoggedOnUser(SYSTEM)");
    }
    revert_guard.active = true;

    win::UniqueHandle h_primary_tok;
    if (level == RunPrivilegeLevel::System) {
        HANDLE raw_primary = nullptr;
        if (!::DuplicateTokenEx(h_sys_tok.get(), MAXIMUM_ALLOWED, nullptr,
                                SecurityImpersonation, TokenPrimary, &raw_primary)) {
            return status_from_last_error("DuplicateTokenEx(SYSTEM Primary)");
        }
        h_primary_tok.reset(raw_primary);
    } else {
        auto ti_pid = start_trusted_installer_service();
        if (!ti_pid.ok()) {
            return ti_pid.status;
        }
        win::UniqueHandle h_ti_proc(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ti_pid.value));
        if (!h_ti_proc) {
            return status_from_last_error("OpenProcess(TrustedInstaller)");
        }
        HANDLE raw_ti_tok = nullptr;
        if (!::OpenProcessToken(h_ti_proc.get(), TOKEN_DUPLICATE | TOKEN_QUERY, &raw_ti_tok)) {
            return status_from_last_error("OpenProcessToken(TrustedInstaller)");
        }
        win::UniqueHandle h_ti_tok(raw_ti_tok);

        HANDLE raw_ti_primary = nullptr;
        if (!::DuplicateTokenEx(h_ti_tok.get(), MAXIMUM_ALLOWED, nullptr,
                                SecurityImpersonation, TokenPrimary, &raw_ti_primary)) {
            return status_from_last_error("DuplicateTokenEx(TrustedInstaller Primary)");
        }
        h_primary_tok.reset(raw_ti_primary);
    }

    std::wstring cmdline = build_writable_cmdline(wfile, wargs);
    if (cmdline.empty()) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Command is empty");
    }
    std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
    cmd_buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.lpDesktop = const_cast<LPWSTR>(L"Winsta0\\Default");
    PROCESS_INFORMATION pi{};

    BOOL ok = ::CreateProcessWithTokenW(
        h_primary_tok.get(), LOGON_WITH_PROFILE, nullptr, cmd_buf.data(),
        CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi);
    if (!ok) {
        std::vector<wchar_t> retry_buf(cmdline.begin(), cmdline.end());
        retry_buf.push_back(L'\0');
        ok = ::CreateProcessWithTokenW(
            h_primary_tok.get(), 0, nullptr, retry_buf.data(),
            CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi);
    }
    if (!ok) {
        return status_from_last_error("CreateProcessWithTokenW");
    }
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return Status::success();
}

DWORD find_shell_explorer_pid() {
    DWORD shell_pid = 0;
    if (HWND shell_wnd = ::GetShellWindow()) {
        ::GetWindowThreadProcessId(shell_wnd, &shell_pid);
        if (shell_pid != 0) {
            return shell_pid;
        }
    }

    DWORD cur_session = 0;
    const BOOL has_cur_session = ::ProcessIdToSessionId(::GetCurrentProcessId(), &cur_session);
    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return 0;
    }
    win::UniqueHandle hsnap(snap);

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (::Process32FirstW(hsnap.get(), &pe)) {
        do {
            if (::_wcsicmp(pe.szExeFile, L"explorer.exe") == 0) {
                DWORD pid_session = 0;
                if (!has_cur_session ||
                    (::ProcessIdToSessionId(pe.th32ProcessID, &pid_session) && pid_session == cur_session)) {
                    return pe.th32ProcessID;
                }
            }
        } while (::Process32NextW(hsnap.get(), &pe));
    }
    return 0;
}

bool acquire_medium_user_token(win::UniqueHandle& out_primary_tok) {
    constexpr DWORD kDupAccess = TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY |
                                 TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID;

    // 1. Primary route: duplicate the interactive desktop shell (explorer.exe) Medium-IL token
    if (const DWORD shell_pid = find_shell_explorer_pid(); shell_pid != 0) {
        win::UniqueHandle h_shell(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, shell_pid));
        if (h_shell) {
            HANDLE raw_shell_tok = nullptr;
            if (::OpenProcessToken(h_shell.get(), TOKEN_DUPLICATE | TOKEN_QUERY, &raw_shell_tok)) {
                win::UniqueHandle shell_tok(raw_shell_tok);
                HANDLE raw_primary = nullptr;
                if (::DuplicateTokenEx(shell_tok.get(), kDupAccess, nullptr,
                                       SecurityImpersonation, TokenPrimary, &raw_primary)) {
                    out_primary_tok.reset(raw_primary);
                    return true;
                }
            }
        }
    }

    // 2. Fallback route: query the split UAC TokenLinkedToken (non-elevated Medium token)
    HANDLE raw_cur = nullptr;
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &raw_cur)) {
        win::UniqueHandle cur_tok(raw_cur);
        TOKEN_LINKED_TOKEN linked{};
        DWORD ret_len = 0;
        if (::GetTokenInformation(cur_tok.get(), TokenLinkedToken, &linked, sizeof(linked), &ret_len) &&
            linked.LinkedToken) {
            win::UniqueHandle linked_tok(linked.LinkedToken);
            HANDLE raw_primary = nullptr;
            if (::DuplicateTokenEx(linked_tok.get(), kDupAccess, nullptr,
                                   SecurityImpersonation, TokenPrimary, &raw_primary)) {
                out_primary_tok.reset(raw_primary);
                return true;
            }
        }
    }
    return false;
}

Status launch_with_primary_token(
    HANDLE primary_tok,
    const std::wstring& wfile,
    const std::wstring& wargs,
    bool is_low_integrity) {
    std::wstring cmdline = build_writable_cmdline(wfile, wargs);
    if (cmdline.empty()) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Command is empty");
    }

    const bool elevated = win::is_process_elevated();
    if (elevated) {
        enable_current_privilege(SE_IMPERSONATE_NAME);
        enable_current_privilege(SE_INCREASE_QUOTA_NAME);
    }

    auto try_spawn = [&](const std::wstring& cmd, DWORD extra_flags, DWORD& out_err) -> bool {
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.lpDesktop = const_cast<LPWSTR>(L"Winsta0\\Default");
        PROCESS_INFORMATION pi{};

        // When elevated, prefer CreateProcessWithTokenW first because Administrator holds
        // SE_IMPERSONATE_NAME (required by CreateProcessWithTokenW) whereas CreateProcessAsUserW
        // requires SE_ASSIGNPRIMARYTOKEN_NAME which Administrator lacks.
        if (elevated) {
            if (!is_low_integrity) {
                std::vector<wchar_t> buf(cmd.begin(), cmd.end());
                buf.push_back(L'\0');
                if (::CreateProcessWithTokenW(primary_tok, LOGON_WITH_PROFILE, nullptr, buf.data(),
                                              extra_flags, nullptr, nullptr, &si, &pi)) {
                    ::CloseHandle(pi.hThread);
                    ::CloseHandle(pi.hProcess);
                    return true;
                }
            }
            {
                std::vector<wchar_t> buf(cmd.begin(), cmd.end());
                buf.push_back(L'\0');
                if (::CreateProcessWithTokenW(primary_tok, 0, nullptr, buf.data(),
                                              extra_flags, nullptr, nullptr, &si, &pi)) {
                    ::CloseHandle(pi.hThread);
                    ::CloseHandle(pi.hProcess);
                    return true;
                }
                out_err = ::GetLastError();
            }
        }

        // Fallback (and primary route when not elevated): CreateProcessAsUserW
        {
            std::vector<wchar_t> buf(cmd.begin(), cmd.end());
            buf.push_back(L'\0');
            if (::CreateProcessAsUserW(primary_tok, nullptr, buf.data(), nullptr, nullptr, FALSE,
                                       extra_flags, nullptr, nullptr, &si, &pi)) {
                ::CloseHandle(pi.hThread);
                ::CloseHandle(pi.hProcess);
                return true;
            }
            out_err = ::GetLastError();
        }
        return false;
    };

    DWORD last_err = 0;
    if (try_spawn(cmdline, 0, last_err)) {
        return Status::success();
    }

    // If target is a document, folder, URL, .msc, or shell verb, delegate to cmd.exe /c start ""
    // under the SAME downgraded token so it still runs at the requested privilege level.
    // Escape cmd.exe metacharacters outside quotes so URLs (e.g. ?a=1&b=2) or paths with '&'/'|'
    // cannot break out into separate shell commands.
    if (last_err == ERROR_BAD_EXE_FORMAT || last_err == ERROR_FILE_NOT_FOUND ||
        last_err == ERROR_PATH_NOT_FOUND || last_err == ERROR_NO_ASSOCIATION) {
        std::wstring escaped;
        escaped.reserve(cmdline.size() + 16);
        bool in_quotes = false;
        for (wchar_t ch : cmdline) {
            if (ch == L'"') {
                in_quotes = !in_quotes;
                escaped.push_back(ch);
            } else if (!in_quotes &&
                       (ch == L'^' || ch == L'&' || ch == L'|' ||
                        ch == L'<' || ch == L'>' || ch == L'(' || ch == L')')) {
                escaped.push_back(L'^');
                escaped.push_back(ch);
            } else {
                escaped.push_back(ch);
            }
        }
        std::wstring shell_cmd = L"cmd.exe /c start \"\" " + escaped;
        DWORD fallback_err = 0;
        if (try_spawn(shell_cmd, CREATE_NO_WINDOW, fallback_err)) {
            return Status::success();
        }
    }

    const char* api_name = is_low_integrity ? "CreateProcessWithTokenW/AsUserW(Low)"
                                            : "CreateProcessWithTokenW/AsUserW(Medium)";
    return Status::error(win::map_win32_error(last_err), last_err,
                         std::string(api_name) + ": " + win::format_win32_error(last_err));
}

Status launch_medium_integrity_process(const std::wstring& wfile, const std::wstring& wargs) {
    win::UniqueHandle med_tok;
    if (!acquire_medium_user_token(med_tok)) {
        return Status::error(ErrorCode::AccessDenied, ERROR_ACCESS_DENIED,
                             KTMT("Unable to obtain standard user token (ensure explorer.exe is running)"));
    }
    return launch_with_primary_token(med_tok.get(), wfile, wargs, false);
}

Status launch_low_integrity_process(const std::wstring& wfile, const std::wstring& wargs) {
    win::UniqueHandle base_tok;
    if (win::is_process_elevated()) {
        // Start from a non-elevated Medium token so BUILTIN\Administrators is already stripped
        acquire_medium_user_token(base_tok);
    }
    if (!base_tok) {
        HANDLE raw_tok = nullptr;
        if (!::OpenProcessToken(::GetCurrentProcess(),
                                TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ADJUST_DEFAULT | TOKEN_ASSIGN_PRIMARY,
                                &raw_tok)) {
            return status_from_last_error("OpenProcessToken");
        }
        base_tok.reset(raw_tok);
    }

    // Strip all privileges and explicitly disable BUILTIN\Administrators SID if present
    SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
    PSID admin_sid = nullptr;
    HANDLE low_tok_raw = nullptr;
    if (::AllocateAndInitializeSid(&nt_auth, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                                   0, 0, 0, 0, 0, 0, &admin_sid)) {
        SID_AND_ATTRIBUTES disable_sids[1]{};
        disable_sids[0].Sid = admin_sid;
        disable_sids[0].Attributes = 0;
        if (!::CreateRestrictedToken(base_tok.get(), DISABLE_MAX_PRIVILEGE,
                                     1, disable_sids, 0, nullptr, 0, nullptr, &low_tok_raw)) {
            ::CreateRestrictedToken(base_tok.get(), DISABLE_MAX_PRIVILEGE,
                                    0, nullptr, 0, nullptr, 0, nullptr, &low_tok_raw);
        }
        ::FreeSid(admin_sid);
    } else {
        ::CreateRestrictedToken(base_tok.get(), DISABLE_MAX_PRIVILEGE,
                                0, nullptr, 0, nullptr, 0, nullptr, &low_tok_raw);
    }
    if (!low_tok_raw) {
        return status_from_last_error("CreateRestrictedToken");
    }
    win::UniqueHandle low_tok(low_tok_raw);

    SID_IDENTIFIER_AUTHORITY ml_auth = SECURITY_MANDATORY_LABEL_AUTHORITY;
    PSID low_sid = nullptr;
    if (!::AllocateAndInitializeSid(&ml_auth, 1, SECURITY_MANDATORY_LOW_RID, 0, 0, 0, 0, 0, 0, 0, &low_sid)) {
        return status_from_last_error("AllocateAndInitializeSid");
    }
    const DWORD sid_len = ::GetLengthSid(low_sid);
    std::vector<uint8_t> tml_buf(sizeof(TOKEN_MANDATORY_LABEL) + sid_len, 0);
    auto* tml = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(tml_buf.data());
    PSID sid_copy = tml_buf.data() + sizeof(TOKEN_MANDATORY_LABEL);
    std::memcpy(sid_copy, low_sid, sid_len);
    tml->Label.Attributes = SE_GROUP_INTEGRITY;
    tml->Label.Sid = sid_copy;
    BOOL ok_il = ::SetTokenInformation(low_tok.get(), TokenIntegrityLevel, tml,
                                       static_cast<DWORD>(tml_buf.size()));
    ::FreeSid(low_sid);
    if (!ok_il) {
        return status_from_last_error("SetTokenInformation(TokenIntegrityLevel)");
    }

    return launch_with_primary_token(low_tok.get(), wfile, wargs, true);
}
} // namespace

void SystemController::set_elevated_privilege_launcher(ElevatedPrivilegeLauncher fn) noexcept {
    g_elevated_launcher = fn;
}

Status SystemController::run_new_task(const std::string& file, const std::string& args, RunPrivilegeLevel privilege) {
    if (file.empty()) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Command is empty");
    }
    std::wstring wfile = win::utf8_to_wide(file);
    std::wstring wargs = win::utf8_to_wide(args);

    if (privilege == RunPrivilegeLevel::Low) {
        return launch_low_integrity_process(wfile, wargs);
    }
    if (privilege == RunPrivilegeLevel::Standard && win::is_process_elevated()) {
        Status st = launch_medium_integrity_process(wfile, wargs);
        if (st.ok() || st.win32_error != ERROR_ELEVATION_REQUIRED) {
            return st;
        }
        // Target manifest requires elevation (e.g. perfmon.exe /res, regedit.exe);
        // fall through to ShellExecuteExW("open") so Windows launches it cleanly.
    }
    if (privilege == RunPrivilegeLevel::Administrator ||
        privilege == RunPrivilegeLevel::System ||
        privilege == RunPrivilegeLevel::TrustedInstaller) {
        // A registered elevated launcher (CMSTPLUA based) handles all high
        // integrity levels. For SYSTEM / TrustedInstaller it relays through an
        // elevated helper before falling back to the in-process token route.
        if (g_elevated_launcher) {
            return g_elevated_launcher(wfile, wargs, privilege);
        }
        if (privilege == RunPrivilegeLevel::System ||
            privilege == RunPrivilegeLevel::TrustedInstaller) {
            return launch_system_or_trusted_installer(wfile, wargs, privilege);
        }
        // No launcher for Administrator: fall through to ShellExecuteExW("runas").
    }

    std::wstring exec_file = wfile;
    std::wstring exec_params = wargs;
    if (exec_params.empty()) {
        split_shell_file_and_params(wfile, exec_file, exec_params);
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC;
    sei.lpVerb = (privilege == RunPrivilegeLevel::Administrator) ? L"runas" : L"open";
    sei.lpFile = exec_file.c_str();
    sei.lpParameters = exec_params.empty() ? nullptr : exec_params.c_str();
    sei.nShow = SW_SHOWNORMAL;

    if (!::ShellExecuteExW(&sei)) {
        return status_from_last_error("ShellExecuteExW");
    }
    return Status::success();
}

Status SystemController::run_new_task(const std::string& file, const std::string& args, bool run_as_admin) {
    return run_new_task(file, args, run_as_admin ? RunPrivilegeLevel::Administrator : RunPrivilegeLevel::Standard);
}

Status SystemController::open_resource_monitor() {
    // perfmon.exe /res carries a highestAvailable manifest; launch directly via ShellExecuteExW
    // instead of forcing a Medium-IL token (which fails with ERROR_ELEVATION_REQUIRED when elevated).
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC;
    sei.lpVerb = L"open";
    sei.lpFile = L"perfmon.exe";
    sei.lpParameters = L"/res";
    sei.nShow = SW_SHOWNORMAL;
    if (!::ShellExecuteExW(&sei)) {
        return status_from_last_error("ShellExecuteExW(perfmon.exe /res)");
    }
    return Status::success();
}

Status SystemController::open_services_mmc() {
    return run_new_task("services.msc", {}, false);
}

Status SystemController::search_online(const std::string& query) {
    if (query.empty()) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Search query is empty");
    }
    std::string encoded;
    encoded.reserve(query.size() * 2);
    for (unsigned char c : query) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            encoded.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            encoded.push_back('+');
        } else {
            char hex[4]{};
            std::snprintf(hex, sizeof(hex), "%%%02X", c);
            encoded.append(hex);
        }
    }
    return run_new_task("https://www.bing.com/search?q=" + encoded, {}, false);
}

Status SystemController::relaunch_as_admin(const std::string& args) {
    wchar_t exe_path[1024]{};
    DWORD len = ::GetModuleFileNameW(nullptr, exe_path, 1024);
    if (len == 0) {
        return status_from_last_error("GetModuleFileNameW");
    }
    const std::string quoted_exe = "\"" + win::wide_to_utf8(exe_path, static_cast<int>(len)) + "\"";
    return run_new_task(quoted_exe, args, RunPrivilegeLevel::Administrator);
}

namespace {

constexpr const wchar_t* kAutoElevateTaskName = L"KTaskManager_AutoElevate";
// 授权 Administrators/SYSTEM 完全控制，并允许已登录用户读取路径与按需触发运行
constexpr const wchar_t* kAutoElevateTaskSddl = L"D:(A;;FA;;;BA)(A;;FA;;;SY)(A;;GRGX;;;AU)";

struct ScopedBstr {
    BSTR ptr = nullptr;
    explicit ScopedBstr(const wchar_t* s) noexcept : ptr(s ? ::SysAllocString(s) : nullptr) {}
    ~ScopedBstr() noexcept {
        if (ptr) ::SysFreeString(ptr);
    }
    ScopedBstr(const ScopedBstr&) = delete;
    ScopedBstr& operator=(const ScopedBstr&) = delete;
};

struct ScopedVariant {
    VARIANT v{};
    ScopedVariant() noexcept { ::VariantInit(&v); }
    explicit ScopedVariant(const wchar_t* s) noexcept {
        ::VariantInit(&v);
        if (s) {
            v.vt = VT_BSTR;
            v.bstrVal = ::SysAllocString(s);
        }
    }
    ~ScopedVariant() noexcept { ::VariantClear(&v); }
    ScopedVariant(const ScopedVariant&) = delete;
    ScopedVariant& operator=(const ScopedVariant&) = delete;
};

bool task_matches_current_exe(IRegisteredTask* task, const std::wstring& cur_exe, bool check_highest) noexcept {
    if (!task || cur_exe.empty()) return false;
    ITaskDefinition* def = nullptr;
    if (FAILED(task->get_Definition(&def)) || !def) return false;

    bool ok = false;
    bool level_ok = !check_highest;
    if (check_highest) {
        IPrincipal* principal = nullptr;
        if (SUCCEEDED(def->get_Principal(&principal)) && principal) {
            TASK_RUNLEVEL_TYPE rl = TASK_RUNLEVEL_LUA;
            if (SUCCEEDED(principal->get_RunLevel(&rl)) && rl == TASK_RUNLEVEL_HIGHEST) {
                level_ok = true;
            }
            principal->Release();
        }
    }

    if (level_ok) {
        IActionCollection* actions = nullptr;
        if (SUCCEEDED(def->get_Actions(&actions)) && actions) {
            IAction* action = nullptr;
            if (SUCCEEDED(actions->get_Item(1, &action)) && action) {
                IExecAction* exec = nullptr;
                if (SUCCEEDED(action->QueryInterface(IID_IExecAction, reinterpret_cast<void**>(&exec))) && exec) {
                    BSTR raw_path = nullptr;
                    if (SUCCEEDED(exec->get_Path(&raw_path)) && raw_path) {
                        std::wstring p(raw_path);
                        ::SysFreeString(raw_path);
                        if (p.size() >= 2 && p.front() == L'"' && p.back() == L'"') {
                            p = p.substr(1, p.size() - 2);
                        }
                        ok = (::_wcsicmp(p.c_str(), cur_exe.c_str()) == 0);
                    }
                    exec->Release();
                }
                action->Release();
            }
            actions->Release();
        }
    }

    def->Release();
    return ok;
}

} // namespace

bool SystemController::try_launch_via_scheduled_task() {
    wchar_t exe_buf[1024]{};
    const DWORD exe_len = ::GetModuleFileNameW(nullptr, exe_buf, static_cast<DWORD>(_countof(exe_buf)));
    if (exe_len == 0 || exe_len >= _countof(exe_buf)) return false;
    const std::wstring cur_exe(exe_buf, exe_len);

    const HRESULT hr_co = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool need_uninit = (hr_co == S_OK || hr_co == S_FALSE);
    struct CoGuard {
        bool uninit;
        ~CoGuard() { if (uninit) ::CoUninitialize(); }
    } co_guard{need_uninit};

    ITaskService* service = nullptr;
    HRESULT hr = ::CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_ITaskService, reinterpret_cast<void**>(&service));
    if (FAILED(hr) || !service) return false;

    bool launched = false;
    ScopedVariant empty;
    if (SUCCEEDED(service->Connect(empty.v, empty.v, empty.v, empty.v))) {
        ITaskFolder* root = nullptr;
        ScopedBstr root_path(L"\\");
        if (root_path.ptr && SUCCEEDED(service->GetFolder(root_path.ptr, &root)) && root) {
            IRegisteredTask* task = nullptr;
            ScopedBstr task_name(kAutoElevateTaskName);
            if (task_name.ptr && SUCCEEDED(root->GetTask(task_name.ptr, &task)) && task) {
                if (task_matches_current_exe(task, cur_exe, false)) {
                    IRunningTask* running = nullptr;
                    if (SUCCEEDED(task->Run(empty.v, &running))) {
                        launched = true;
                        if (running) running->Release();
                    }
                }
                task->Release();
            }
            root->Release();
        }
    }
    service->Release();
    return launched;
}

Status SystemController::sync_auto_elevate_scheduled_task(bool enable) {
    if (!is_elevated()) {
        return Status::error(ErrorCode::AccessDenied, ERROR_ACCESS_DENIED,
                             "Administrator privileges required to manage scheduled task");
    }

    const HRESULT hr_co = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool need_uninit = (hr_co == S_OK || hr_co == S_FALSE);
    struct CoGuard {
        bool uninit;
        ~CoGuard() { if (uninit) ::CoUninitialize(); }
    } co_guard{need_uninit};

    ITaskService* service = nullptr;
    HRESULT hr = ::CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_ITaskService, reinterpret_cast<void**>(&service));
    if (FAILED(hr) || !service) {
        return Status::error(ErrorCode::SystemError, static_cast<uint32_t>(hr), "CoCreateInstance(TaskScheduler) failed");
    }

    ScopedVariant empty;
    hr = service->Connect(empty.v, empty.v, empty.v, empty.v);
    if (FAILED(hr)) {
        service->Release();
        return Status::error(ErrorCode::SystemError, static_cast<uint32_t>(hr), "ITaskService::Connect failed");
    }

    ITaskFolder* root = nullptr;
    ScopedBstr root_path(L"\\");
    hr = root_path.ptr ? service->GetFolder(root_path.ptr, &root) : E_OUTOFMEMORY;
    if (FAILED(hr) || !root) {
        service->Release();
        return Status::error(ErrorCode::SystemError, static_cast<uint32_t>(hr), "ITaskService::GetFolder failed");
    }

    ScopedBstr task_name(kAutoElevateTaskName);
    if (!enable) {
        hr = task_name.ptr ? root->DeleteTask(task_name.ptr, 0) : E_OUTOFMEMORY;
        root->Release();
        service->Release();
        if (SUCCEEDED(hr) || HRESULT_CODE(hr) == ERROR_FILE_NOT_FOUND || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
            return Status::success();
        }
        return Status::error(ErrorCode::SystemError, static_cast<uint32_t>(hr), "DeleteTask failed");
    }

    wchar_t exe_buf[1024]{};
    const DWORD exe_len = ::GetModuleFileNameW(nullptr, exe_buf, static_cast<DWORD>(_countof(exe_buf)));
    if (exe_len == 0 || exe_len >= _countof(exe_buf)) {
        root->Release();
        service->Release();
        return status_from_last_error("GetModuleFileNameW");
    }
    const std::wstring cur_exe(exe_buf, exe_len);
    std::wstring cur_dir;
    const size_t slash = cur_exe.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        cur_dir = cur_exe.substr(0, slash);
    }

    // 若计划任务已存在且路径与最高权限一致，则无需重复写入
    {
        IRegisteredTask* existing = nullptr;
        if (task_name.ptr && SUCCEEDED(root->GetTask(task_name.ptr, &existing)) && existing) {
            const bool up_to_date = task_matches_current_exe(existing, cur_exe, true);
            existing->Release();
            if (up_to_date) {
                root->Release();
                service->Release();
                return Status::success();
            }
        }
    }

    ITaskDefinition* def = nullptr;
    hr = service->NewTask(0, &def);
    if (FAILED(hr) || !def) {
        root->Release();
        service->Release();
        return Status::error(ErrorCode::SystemError, static_cast<uint32_t>(hr), "ITaskService::NewTask failed");
    }

    IPrincipal* principal = nullptr;
    if (SUCCEEDED(def->get_Principal(&principal)) && principal) {
        principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN);
        principal->put_RunLevel(TASK_RUNLEVEL_HIGHEST);
        principal->Release();
    }

    ITaskSettings* settings = nullptr;
    if (SUCCEEDED(def->get_Settings(&settings)) && settings) {
        settings->put_AllowDemandStart(VARIANT_TRUE);
        settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
        settings->put_StopIfGoingOnBatteries(VARIANT_FALSE);
        settings->put_StartWhenAvailable(VARIANT_FALSE);
        settings->put_MultipleInstances(TASK_INSTANCES_PARALLEL);
        ScopedBstr no_limit(L"PT0S");
        if (no_limit.ptr) {
            settings->put_ExecutionTimeLimit(no_limit.ptr);
        }
        settings->Release();
    }

    IActionCollection* actions = nullptr;
    if (SUCCEEDED(def->get_Actions(&actions)) && actions) {
        IAction* action = nullptr;
        if (SUCCEEDED(actions->Create(TASK_ACTION_EXEC, &action)) && action) {
            IExecAction* exec = nullptr;
            if (SUCCEEDED(action->QueryInterface(IID_IExecAction, reinterpret_cast<void**>(&exec))) && exec) {
                ScopedBstr exe_bstr(cur_exe.c_str());
                if (exe_bstr.ptr) exec->put_Path(exe_bstr.ptr);
                if (!cur_dir.empty()) {
                    ScopedBstr dir_bstr(cur_dir.c_str());
                    if (dir_bstr.ptr) exec->put_WorkingDirectory(dir_bstr.ptr);
                }
                exec->Release();
            }
            action->Release();
        }
        actions->Release();
    }

    IRegisteredTask* registered = nullptr;
    ScopedVariant sddl_var(kAutoElevateTaskSddl);
    hr = root->RegisterTaskDefinition(
        task_name.ptr, def, TASK_CREATE_OR_UPDATE,
        empty.v, empty.v, TASK_LOGON_INTERACTIVE_TOKEN, sddl_var.v, &registered);
    if (FAILED(hr)) {
        hr = root->RegisterTaskDefinition(
            task_name.ptr, def, TASK_CREATE_OR_UPDATE,
            empty.v, empty.v, TASK_LOGON_INTERACTIVE_TOKEN, empty.v, &registered);
    }
    if (registered) registered->Release();
    def->Release();
    root->Release();
    service->Release();

    return SUCCEEDED(hr)
        ? Status::success()
        : Status::error(ErrorCode::SystemError, static_cast<uint32_t>(hr), "RegisterTaskDefinition failed");
}

namespace {

constexpr wchar_t kTaskMgrIfeoKey[] =
    L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\taskmgr.exe";

std::wstring get_current_exe_path_w() {
    wchar_t buf[1024]{};
    const DWORD len = ::GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(_countof(buf)));
    if (len == 0 || len >= _countof(buf)) {
        return {};
    }
    return std::wstring(buf, len);
}

std::wstring extract_debugger_exe_path(std::wstring raw) {
    while (!raw.empty() && (raw.front() == L' ' || raw.front() == L'\t')) raw.erase(raw.begin());
    while (!raw.empty() && (raw.back() == L' ' || raw.back() == L'\t')) raw.pop_back();
    if (raw.empty()) return {};
    if (raw.front() == L'"') {
        const size_t close_q = raw.find(L'"', 1);
        if (close_q != std::wstring::npos) {
            return raw.substr(1, close_q - 1);
        }
        return raw.substr(1);
    }
    const size_t sp = raw.find(L' ');
    return (sp == std::wstring::npos) ? raw : raw.substr(0, sp);
}

std::wstring read_taskmgr_ifeo_debugger_w() noexcept {
    win::UniqueRegKey key;
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, kTaskMgrIfeoKey, 0,
                        KEY_READ | KEY_WOW64_64KEY, key.put()) != ERROR_SUCCESS) {
        return {};
    }
    std::wstring val;
    if (!win::query_reg_wstring(key.get(), L"Debugger", val)) {
        return {};
    }
    return extract_debugger_exe_path(std::move(val));
}

} // namespace

bool SystemController::is_replacing_system_task_manager() noexcept {
    const std::wstring self_exe = get_current_exe_path_w();
    if (self_exe.empty()) return false;
    const std::wstring dbg_exe = read_taskmgr_ifeo_debugger_w();
    return !dbg_exe.empty() && ::_wcsicmp(dbg_exe.c_str(), self_exe.c_str()) == 0;
}

namespace {

constexpr const wchar_t* kFileLockShellKeys[] = {
    L"Software\\Classes\\*\\shell\\KTaskManagerFileLock",
    L"Software\\Classes\\Directory\\shell\\KTaskManagerFileLock"
};

} // namespace

bool SystemController::is_file_lock_context_menu_enabled() noexcept {
    win::UniqueRegKey key;
    const std::wstring cmd_key = std::wstring(kFileLockShellKeys[0]) + L"\\command";
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, cmd_key.c_str(), 0, KEY_QUERY_VALUE, key.put()) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t buf[1024]{};
    DWORD bytes = sizeof(buf);
    DWORD type = 0;
    if (::RegQueryValueExW(key.get(), nullptr, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bytes) != ERROR_SUCCESS) {
        return false;
    }
    return (type == REG_SZ || type == REG_EXPAND_SZ) && buf[0] != L'\0';
}

Status SystemController::set_file_lock_context_menu_enabled(bool enable) {
    if (!enable) {
        for (const wchar_t* subkey : kFileLockShellKeys) {
            const LONG rc = ::RegDeleteTreeW(HKEY_CURRENT_USER, subkey);
            if (rc != ERROR_SUCCESS && rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND) {
                return Status::error(
                    rc == ERROR_ACCESS_DENIED ? ErrorCode::AccessDenied : ErrorCode::SystemError,
                    static_cast<uint32_t>(rc),
                    "RegDeleteTreeW(KTaskManagerFileLock)");
            }
        }
        return Status::success();
    }

    const std::wstring self_exe = get_current_exe_path_w();
    if (self_exe.empty()) {
        return status_from_last_error("GetModuleFileNameW");
    }
    const std::wstring label_w = win::utf8_to_wide(KTMT("Inspect file locks with KTaskmgr"));
    const std::wstring icon_val = L"\"" + self_exe + L"\",0";
    const std::wstring cmd_val = L"\"" + self_exe + L"\" --check-lock \"%1\"";

    auto write_sz = [](HKEY hkey, const wchar_t* name, const std::wstring& val) -> LONG {
        return ::RegSetValueExW(
            hkey, name, 0, REG_SZ,
            reinterpret_cast<const BYTE*>(val.c_str()),
            static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
    };

    for (const wchar_t* subkey : kFileLockShellKeys) {
        win::UniqueRegKey root_key;
        LONG rc = ::RegCreateKeyExW(
            HKEY_CURRENT_USER, subkey, 0, nullptr, REG_OPTION_NON_VOLATILE,
            KEY_SET_VALUE, nullptr, root_key.put(), nullptr);
        if (rc != ERROR_SUCCESS) {
            return Status::error(
                rc == ERROR_ACCESS_DENIED ? ErrorCode::AccessDenied : ErrorCode::SystemError,
                static_cast<uint32_t>(rc),
                "RegCreateKeyExW(KTaskManagerFileLock)");
        }
        if ((rc = write_sz(root_key.get(), nullptr, label_w)) != ERROR_SUCCESS ||
            (rc = write_sz(root_key.get(), L"Icon", icon_val)) != ERROR_SUCCESS) {
            return Status::error(ErrorCode::SystemError, static_cast<uint32_t>(rc), "RegSetValueExW(KTaskManagerFileLock)");
        }

        win::UniqueRegKey cmd_key;
        const std::wstring cmd_sub = std::wstring(subkey) + L"\\command";
        rc = ::RegCreateKeyExW(
            HKEY_CURRENT_USER, cmd_sub.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
            KEY_SET_VALUE, nullptr, cmd_key.put(), nullptr);
        if (rc != ERROR_SUCCESS) {
            return Status::error(ErrorCode::SystemError, static_cast<uint32_t>(rc), "RegCreateKeyExW(command)");
        }
        if ((rc = write_sz(cmd_key.get(), nullptr, cmd_val)) != ERROR_SUCCESS) {
            return Status::error(ErrorCode::SystemError, static_cast<uint32_t>(rc), "RegSetValueExW(command)");
        }
    }
    return Status::success();
}

Status SystemController::set_replace_system_task_manager(bool enable) {
    if (enable) {
        const std::wstring self_exe = get_current_exe_path_w();
        if (self_exe.empty()) {
            return status_from_last_error("GetModuleFileNameW");
        }
        win::UniqueRegKey key;
        const LONG rc = ::RegCreateKeyExW(
            HKEY_LOCAL_MACHINE, kTaskMgrIfeoKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
            KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, key.put(), nullptr);
        if (rc != ERROR_SUCCESS) {
            if (rc == ERROR_ACCESS_DENIED) {
                return Status::error(ErrorCode::AccessDenied, ERROR_ACCESS_DENIED,
                                     KTMT("Administrator privileges are required to replace the system Task Manager"));
            }
            return Status::error(win::map_win32_error(static_cast<DWORD>(rc)),
                                 static_cast<DWORD>(rc),
                                 "RegCreateKeyExW: " + win::format_win32_error(static_cast<DWORD>(rc)));
        }

        const std::wstring quoted = L"\"" + self_exe + L"\"";
        const DWORD cb = static_cast<DWORD>((quoted.size() + 1) * sizeof(wchar_t));
        const LONG wrc = ::RegSetValueExW(key.get(), L"Debugger", 0, REG_SZ,
                                          reinterpret_cast<const BYTE*>(quoted.c_str()), cb);
        if (wrc != ERROR_SUCCESS) {
            return Status::error(win::map_win32_error(static_cast<DWORD>(wrc)),
                                 static_cast<DWORD>(wrc),
                                 "RegSetValueExW(Debugger): " + win::format_win32_error(static_cast<DWORD>(wrc)));
        }
        return Status::success();
    }

    win::UniqueRegKey key;
    const LONG rc = ::RegOpenKeyExW(HKEY_LOCAL_MACHINE, kTaskMgrIfeoKey, 0,
                                    KEY_SET_VALUE | KEY_WOW64_64KEY, key.put());
    if (rc == ERROR_FILE_NOT_FOUND) {
        return Status::success();
    }
    if (rc != ERROR_SUCCESS) {
        if (rc == ERROR_ACCESS_DENIED) {
            return Status::error(ErrorCode::AccessDenied, ERROR_ACCESS_DENIED,
                                 KTMT("Administrator privileges are required to restore the system Task Manager"));
        }
        return Status::error(win::map_win32_error(static_cast<DWORD>(rc)),
                             static_cast<DWORD>(rc),
                             "RegOpenKeyExW: " + win::format_win32_error(static_cast<DWORD>(rc)));
    }
    const LONG drc = ::RegDeleteValueW(key.get(), L"Debugger");
    if (drc != ERROR_SUCCESS && drc != ERROR_FILE_NOT_FOUND) {
        return Status::error(win::map_win32_error(static_cast<DWORD>(drc)),
                             static_cast<DWORD>(drc),
                             "RegDeleteValueW(Debugger): " + win::format_win32_error(static_cast<DWORD>(drc)));
    }
    return Status::success();
}

namespace {

bool has_taskmgr_ifeo_debugger() noexcept {
    return !read_taskmgr_ifeo_debugger_w().empty();
}

std::wstring get_native_taskmgr_path_w() {
    wchar_t sys_dir[MAX_PATH]{};
    const UINT len = ::GetSystemDirectoryW(sys_dir, static_cast<UINT>(_countof(sys_dir)));
    if (len > 0 && len < _countof(sys_dir)) {
        std::wstring path(sys_dir, len);
        if (!path.empty() && path.back() != L'\\') {
            path.push_back(L'\\');
        }
        path += L"taskmgr.exe";
        return path;
    }
    return L"C:\\Windows\\System32\\taskmgr.exe";
}

} // namespace

Status SystemController::open_native_task_manager() {
    const std::wstring taskmgr_path = get_native_taskmgr_path_w();

    // If IFEO Debugger is not configured, launch taskmgr.exe normally.
    if (!has_taskmgr_ifeo_debugger()) {
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_NOASYNC;
        sei.lpVerb = L"open";
        sei.lpFile = taskmgr_path.c_str();
        sei.nShow = SW_SHOWNORMAL;
        if (!::ShellExecuteExW(&sei)) {
            return status_from_last_error("ShellExecuteExW(taskmgr.exe)");
        }
        return Status::success();
    }

    // IFEO Debugger is active: CreateProcessW with DEBUG_ONLY_THIS_PROCESS
    // bypasses the IFEO Debugger redirect without touching the registry.
    // Detach immediately before resuming the main thread so taskmgr.exe runs natively.
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (::CreateProcessW(taskmgr_path.c_str(), nullptr, nullptr, nullptr, FALSE,
                         DEBUG_ONLY_THIS_PROCESS | CREATE_SUSPENDED,
                         nullptr, nullptr, &si, &pi)) {
        ::DebugSetProcessKillOnExit(FALSE);
        ::DebugActiveProcessStop(pi.dwProcessId);
        ::ResumeThread(pi.hThread);
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
        return Status::success();
    }

    const DWORD err = ::GetLastError();
    if (err == ERROR_ELEVATION_REQUIRED && !is_elevated()) {
        // taskmgr.exe has highestAvailable manifest; relay via an elevated self-helper.
        const std::wstring self_exe = get_current_exe_path_w();
        if (!self_exe.empty()) {
            const std::string quoted_exe = "\"" + win::wide_to_utf8(self_exe.c_str(), static_cast<int>(self_exe.size())) + "\"";
            return run_new_task(quoted_exe, "--open-native-taskmgr", RunPrivilegeLevel::Administrator);
        }
    }

    return Status::error(win::map_win32_error(err), err,
                         "CreateProcessW(taskmgr.exe): " + win::format_win32_error(err));
}

namespace {

constexpr wchar_t kRunMruKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\RunMRU";

std::wstring strip_run_mru_suffix(std::wstring s) {
    // Windows RunMRU stores each command with a trailing "\1" suffix.
    if (s.size() >= 2 && s[s.size() - 2] == L'\\' && s[s.size() - 1] == L'1') {
        s.resize(s.size() - 2);
    }
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t' || s.front() == L'\r' || s.front() == L'\n')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'\r' || s.back() == L'\n')) {
        s.pop_back();
    }
    return s;
}

} // namespace

std::vector<std::string> SystemController::get_run_mru_history() {
    std::vector<std::string> result;
    win::UniqueRegKey key;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, kRunMruKey, 0, KEY_READ, key.put()) != ERROR_SUCCESS) {
        return result;
    }

    std::wstring mru_list;
    if (!win::query_reg_wstring(key.get(), L"MRUList", mru_list) || mru_list.empty()) {
        return result;
    }

    std::vector<std::wstring> seen;
    seen.reserve(mru_list.size());
    result.reserve(mru_list.size());

    for (wchar_t ch : mru_list) {
        if (!((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z'))) {
            continue;
        }
        wchar_t val_name[2] = {ch, L'\0'};
        std::wstring raw;
        if (!win::query_reg_wstring(key.get(), val_name, raw)) {
            continue;
        }
        std::wstring cmd = strip_run_mru_suffix(std::move(raw));
        if (cmd.empty()) {
            continue;
        }
        bool dup = false;
        for (const auto& prev : seen) {
            if (::_wcsicmp(prev.c_str(), cmd.c_str()) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        seen.push_back(cmd);
        result.push_back(win::wide_to_utf8(cmd.c_str(), static_cast<int>(cmd.size())));
    }
    return result;
}

void SystemController::record_run_mru_history(const std::string& command) {
    std::wstring wcmd = strip_run_mru_suffix(win::utf8_to_wide(command));
    if (wcmd.empty()) {
        return;
    }

    win::UniqueRegKey key;
    if (::RegCreateKeyExW(HKEY_CURRENT_USER, kRunMruKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
                          KEY_READ | KEY_WRITE, nullptr, key.put(), nullptr) != ERROR_SUCCESS) {
        return;
    }

    std::wstring raw_mru;
    (void)win::query_reg_wstring(key.get(), L"MRUList", raw_mru);

    // Normalize MRUList to unique lowercase 'a'..'z' slots.
    std::wstring mru;
    for (wchar_t ch : raw_mru) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
        if (ch < L'a' || ch > L'z') {
            continue;
        }
        if (mru.find(ch) == std::wstring::npos) {
            mru.push_back(ch);
        }
    }

    // Check if command already exists in any active slot.
    wchar_t target_slot = L'\0';
    for (wchar_t ch : mru) {
        wchar_t val_name[2] = {ch, L'\0'};
        std::wstring existing;
        if (win::query_reg_wstring(key.get(), val_name, existing)) {
            std::wstring cleaned = strip_run_mru_suffix(std::move(existing));
            if (::_wcsicmp(cleaned.c_str(), wcmd.c_str()) == 0) {
                target_slot = ch;
                break;
            }
        }
    }

    if (target_slot != L'\0') {
        const size_t pos = mru.find(target_slot);
        if (pos != std::wstring::npos) {
            mru.erase(pos, 1);
        }
        mru.insert(mru.begin(), target_slot);
    } else {
        // Find first unused letter 'a'..'z', or evict LRU slot if all 26 are occupied.
        for (wchar_t ch = L'a'; ch <= L'z'; ++ch) {
            if (mru.find(ch) == std::wstring::npos) {
                target_slot = ch;
                break;
            }
        }
        if (target_slot == L'\0') {
            target_slot = mru.back();
            mru.pop_back();
        }
        mru.insert(mru.begin(), target_slot);
    }

    const std::wstring stored = wcmd + L"\\1";
    wchar_t slot_name[2] = {target_slot, L'\0'};
    const DWORD val_cb = static_cast<DWORD>((stored.size() + 1) * sizeof(wchar_t));
    (void)::RegSetValueExW(key.get(), slot_name, 0, REG_SZ,
                           reinterpret_cast<const BYTE*>(stored.c_str()), val_cb);

    const DWORD mru_cb = static_cast<DWORD>((mru.size() + 1) * sizeof(wchar_t));
    (void)::RegSetValueExW(key.get(), L"MRUList", 0, REG_SZ,
                           reinterpret_cast<const BYTE*>(mru.c_str()), mru_cb);
}

Status StartupController::delete_startup_entry(const StartupAppInfo& item) {
    HKEY root = HKEY_CURRENT_USER;
    const wchar_t* run_subkey = nullptr;
    switch (item.source) {
        case StartupSource::RegistryCurrentUser:
            root = HKEY_CURRENT_USER;
            run_subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
            break;
        case StartupSource::RegistryLocalMachine:
            root = HKEY_LOCAL_MACHINE;
            run_subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
            break;
        case StartupSource::RegistryLocalMachineWow64:
            root = HKEY_LOCAL_MACHINE;
            run_subkey = L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run";
            break;
        case StartupSource::RegistryCurrentUserRunOnce:
            root = HKEY_CURRENT_USER;
            run_subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce";
            break;
        case StartupSource::RegistryLocalMachineRunOnce:
            root = HKEY_LOCAL_MACHINE;
            run_subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce";
            break;
        case StartupSource::RegistryLocalMachineWow64RunOnce:
            root = HKEY_LOCAL_MACHINE;
            run_subkey = L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\RunOnce";
            break;
        case StartupSource::PolicyRunCurrentUser:
            root = HKEY_CURRENT_USER;
            run_subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer\\Run";
            break;
        case StartupSource::PolicyRunLocalMachine:
            root = HKEY_LOCAL_MACHINE;
            run_subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer\\Run";
            break;
        case StartupSource::StartupFolderCurrentUser:
        case StartupSource::StartupFolderCommon: {
            // Only delete the shortcut/file inside the Startup folder (item.command); never fall back
            // to item.target_path which points to the application's actual executable.
            if (item.command.empty()) {
                return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Empty startup shortcut path");
            }
            std::wstring wp = win::utf8_to_wide(item.command);
            if (!::DeleteFileW(wp.c_str())) {
                return status_from_last_error("DeleteFileW");
            }
            // Clean up any stale StartupApproved entry for this shortcut filename
            if (!item.registry_value_name.empty()) {
                HKEY app_root = (item.source == StartupSource::StartupFolderCurrentUser) ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
                win::UniqueRegKey app_key;
                if (::RegOpenKeyExW(app_root, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder",
                                    0, KEY_SET_VALUE, app_key.put()) == ERROR_SUCCESS) {
                    std::wstring wval = win::utf8_to_wide(item.registry_value_name);
                    ::RegDeleteValueW(app_key.get(), wval.c_str());
                }
            }
            return Status::success();
        }
        case StartupSource::ScheduledTask: {
            HRESULT hr_co = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const bool need_uninit = (hr_co == S_OK || hr_co == S_FALSE);
            auto cleanup_co = [&]() {
                if (need_uninit) ::CoUninitialize();
            };

            ITaskService* svc = nullptr;
            HRESULT hr = ::CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                            IID_ITaskService, reinterpret_cast<void**>(&svc));
            if (FAILED(hr) || !svc) {
                cleanup_co();
                return Status::error(ErrorCode::SystemError, static_cast<DWORD>(hr), KTMT("Unable to connect to Task Scheduler service"));
            }
            VARIANT empty;
            ::VariantInit(&empty);
            hr = svc->Connect(empty, empty, empty, empty);
            if (FAILED(hr)) {
                svc->Release();
                cleanup_co();
                return Status::error(ErrorCode::SystemError, static_cast<DWORD>(hr), KTMT("Failed to connect to Task Scheduler"));
            }

            std::wstring full_path = win::utf8_to_wide(item.registry_value_name);
            size_t slash = full_path.find_last_of(L'\\');
            std::wstring folder_path = (slash == std::wstring::npos || slash == 0) ? L"\\" : full_path.substr(0, slash);
            std::wstring task_name = (slash == std::wstring::npos) ? full_path : full_path.substr(slash + 1);

            ITaskFolder* folder = nullptr;
            BSTR bfolder = ::SysAllocString(folder_path.c_str());
            hr = bfolder ? svc->GetFolder(bfolder, &folder) : E_OUTOFMEMORY;
            if (bfolder) ::SysFreeString(bfolder);
            if (FAILED(hr) || !folder) {
                svc->Release();
                cleanup_co();
                return Status::error(ErrorCode::NotFound, static_cast<DWORD>(hr), KTMT("Scheduled task folder not found"));
            }

            BSTR btask = ::SysAllocString(task_name.c_str());
            hr = btask ? folder->DeleteTask(btask, 0) : E_OUTOFMEMORY;
            if (btask) ::SysFreeString(btask);
            folder->Release();
            svc->Release();
            cleanup_co();

            if (FAILED(hr)) {
                DWORD werr = (HRESULT_FACILITY(hr) == FACILITY_WIN32) ? HRESULT_CODE(hr) : static_cast<DWORD>(hr);
                return Status::error(win::map_win32_error(werr), werr,
                                     KTMT("Failed to delete scheduled task (administrator privileges may be required)"));
            }
            return Status::success();
        }
        case StartupSource::ImageFileExecution: {
            std::wstring sub = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\" +
                               win::utf8_to_wide(item.registry_value_name);
            win::UniqueRegKey key;
            LONG rc = ::RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, KEY_SET_VALUE, key.put());
            if (rc != ERROR_SUCCESS) {
                return Status::error(win::map_win32_error(static_cast<DWORD>(rc)), static_cast<DWORD>(rc),
                                     "RegOpenKeyExW(IFEO): " + win::format_win32_error(static_cast<DWORD>(rc)));
            }
            rc = ::RegDeleteValueW(key.get(), L"Debugger");
            if (rc != ERROR_SUCCESS) {
                return Status::error(win::map_win32_error(static_cast<DWORD>(rc)), static_cast<DWORD>(rc),
                                     "RegDeleteValueW(Debugger): " + win::format_win32_error(static_cast<DWORD>(rc)));
            }
            return Status::success();
        }
        default:
            return Status::error(ErrorCode::NotSupported, ERROR_NOT_SUPPORTED, KTMT("This startup item type does not support direct deletion; please disable it or use the corresponding management tool"));
    }

    win::UniqueRegKey key;
    LONG rc = ::RegOpenKeyExW(root, run_subkey, 0, KEY_SET_VALUE, key.put());
    if (rc != ERROR_SUCCESS) {
        return Status::error(win::map_win32_error(static_cast<DWORD>(rc)), static_cast<DWORD>(rc),
                             "RegOpenKeyExW: " + win::format_win32_error(static_cast<DWORD>(rc)));
    }
    std::wstring vname = win::utf8_to_wide(item.registry_value_name.empty() ? item.name : item.registry_value_name);
    rc = ::RegDeleteValueW(key.get(), vname.c_str());
    if (rc != ERROR_SUCCESS) {
        return Status::error(win::map_win32_error(static_cast<DWORD>(rc)), static_cast<DWORD>(rc),
                             "RegDeleteValueW: " + win::format_win32_error(static_cast<DWORD>(rc)));
    }
    return Status::success();
}

Result<std::vector<uint32_t>> SystemController::find_file_locking_pids(const std::string& file_path) {
    if (file_path.empty()) {
        return Result<std::vector<uint32_t>>::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, KTMT("File path is empty"));
    }
    HMODULE rm = ::LoadLibraryW(L"rstrtmgr.dll");
    if (!rm) {
        return Result<std::vector<uint32_t>>::error(ErrorCode::NotSupported, ::GetLastError(), KTMT("Unable to load rstrtmgr.dll"));
    }

    struct KtmRmUniqueProcess {
        DWORD dwProcessId;
        FILETIME ProcessStartTime;
    };
    struct KtmRmProcessInfo {
        KtmRmUniqueProcess Process;
        WCHAR strAppName[256];
        WCHAR strServiceShortName[64];
        DWORD ApplicationType;
        ULONG AppStatus;
        DWORD TSSessionId;
        BOOL bRestartable;
    };

    using RmStartSessionFn = DWORD(WINAPI*)(DWORD*, DWORD, WCHAR*);
    using RmRegisterResourcesFn = DWORD(WINAPI*)(DWORD, UINT, LPCWSTR*, UINT, void*, UINT, LPCWSTR*);
    using RmGetListFn = DWORD(WINAPI*)(DWORD, UINT*, UINT*, KtmRmProcessInfo*, LPDWORD);
    using RmEndSessionFn = DWORD(WINAPI*)(DWORD);

    auto pStart = reinterpret_cast<RmStartSessionFn>(::GetProcAddress(rm, "RmStartSession"));
    auto pReg   = reinterpret_cast<RmRegisterResourcesFn>(::GetProcAddress(rm, "RmRegisterResources"));
    auto pList  = reinterpret_cast<RmGetListFn>(::GetProcAddress(rm, "RmGetList"));
    auto pEnd   = reinterpret_cast<RmEndSessionFn>(::GetProcAddress(rm, "RmEndSession"));

    if (!pStart || !pReg || !pList || !pEnd) {
        ::FreeLibrary(rm);
        return Result<std::vector<uint32_t>>::error(ErrorCode::NotSupported, ERROR_PROC_NOT_FOUND, KTMT("Restart Manager API is unavailable"));
    }

    DWORD session = 0;
    WCHAR sess_key[64]{};
    DWORD rc = pStart(&session, 0, sess_key);
    if (rc != ERROR_SUCCESS) {
        ::FreeLibrary(rm);
        return Result<std::vector<uint32_t>>::error(win::map_win32_error(rc), rc, "RmStartSession: " + win::format_win32_error(rc));
    }

    std::wstring wpath = win::utf8_to_wide(file_path);
    LPCWSTR paths[1] = {wpath.c_str()};
    rc = pReg(session, 1, paths, 0, nullptr, 0, nullptr);
    if (rc != ERROR_SUCCESS) {
        pEnd(session);
        ::FreeLibrary(rm);
        return Result<std::vector<uint32_t>>::error(
            win::map_win32_error(rc), rc, "RmRegisterResources: " + win::format_win32_error(rc));
    }

    std::vector<uint32_t> pids;
    UINT needed = 0;
    UINT count = 0;
    DWORD reason = 0;
    rc = pList(session, &needed, &count, nullptr, &reason);
    for (int attempt = 0; attempt < 4 && rc == ERROR_MORE_DATA && needed > 0; ++attempt) {
        std::vector<KtmRmProcessInfo> infos(needed + 4);
        count = static_cast<UINT>(infos.size());
        rc = pList(session, &needed, &count, infos.data(), &reason);
        if (rc == ERROR_SUCCESS) {
            for (UINT i = 0; i < count; ++i) {
                pids.push_back(infos[i].Process.dwProcessId);
            }
            break;
        }
    }
    pEnd(session);
    ::FreeLibrary(rm);
    if (rc != ERROR_SUCCESS && rc != ERROR_MORE_DATA) {
        return Result<std::vector<uint32_t>>::error(
            win::map_win32_error(rc), rc, "RmGetList: " + win::format_win32_error(rc));
    }
    return Result<std::vector<uint32_t>>::success(std::move(pids));
}

SystemController::MemoryPurgeResult SystemController::purge_system_memory(MemoryPurgeAction action) {
    MemoryPurgeResult res;
    if (!win::is_process_elevated()) {
        res.status = Status::error(ErrorCode::AccessDenied, ERROR_ACCESS_DENIED,
                                   "Administrator elevation required to purge system memory lists");
        return res;
    }

    // Enable SeProfileSingleProcessPrivilege on current process token
    HANDLE tok_raw = nullptr;
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok_raw)) {
        LUID luid{};
        if (::LookupPrivilegeValueW(nullptr, L"SeProfileSingleProcessPrivilege", &luid)) {
            TOKEN_PRIVILEGES tp{};
            tp.PrivilegeCount = 1;
            tp.Privileges[0].Luid = luid;
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            ::AdjustTokenPrivileges(tok_raw, FALSE, &tp, sizeof(tp), nullptr, nullptr);
        }
        ::CloseHandle(tok_raw);
    }

    using NtSetSystemInformationFn = LONG(NTAPI*)(ULONG SystemInformationClass, PVOID SystemInformation, ULONG Length);
    auto fn_nt_set = reinterpret_cast<NtSetSystemInformationFn>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtSetSystemInformation"));
    if (!fn_nt_set) {
        res.status = Status::error(ErrorCode::NotSupported, 0, "NtSetSystemInformation unavailable");
        return res;
    }

    MEMORYSTATUSEX ms_before{};
    ms_before.dwLength = sizeof(ms_before);
    if (::GlobalMemoryStatusEx(&ms_before)) {
        res.before_available_bytes = ms_before.ullAvailPhys;
    }

    auto exec_cmd = [&](DWORD cmd) -> LONG {
        return fn_nt_set(80 /*SystemMemoryListInformation*/, &cmd, sizeof(cmd));
    };

    LONG st = 0;
    switch (action) {
        case MemoryPurgeAction::PurgeStandbyList:
            st = exec_cmd(4 /*MemoryPurgeStandbyList*/);
            break;
        case MemoryPurgeAction::PurgePriority0Standby:
            st = exec_cmd(5 /*MemoryPurgeLowPriorityStandbyList*/);
            break;
        case MemoryPurgeAction::FlushModifiedList:
            st = exec_cmd(3 /*MemoryFlushModifiedList*/);
            break;
        case MemoryPurgeAction::EmptyWorkingSets:
            st = exec_cmd(2 /*MemoryEmptyWorkingSets*/);
            break;
        case MemoryPurgeAction::PurgeAll:
            st = exec_cmd(2 /*MemoryEmptyWorkingSets*/);
            if (st == 0) st = exec_cmd(3 /*MemoryFlushModifiedList*/);
            if (st == 0) st = exec_cmd(4 /*MemoryPurgeStandbyList*/);
            break;
    }

    MEMORYSTATUSEX ms_after{};
    ms_after.dwLength = sizeof(ms_after);
    if (::GlobalMemoryStatusEx(&ms_after)) {
        res.after_available_bytes = ms_after.ullAvailPhys;
    }
    if (res.after_available_bytes > res.before_available_bytes) {
        res.freed_bytes = res.after_available_bytes - res.before_available_bytes;
    }

    if (st != 0) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "NtSetSystemInformation failed: 0x%08lX", static_cast<unsigned long>(st));
        res.status = Status::error(ErrorCode::AccessDenied, static_cast<uint32_t>(st), buf);
    } else {
        res.status = Status::success();
    }
    return res;
}

Status SystemController::remove_bluetooth_device(const std::string& mac_address) {
    unsigned int b[6]{};
    if (std::sscanf(mac_address.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x",
                    &b[5], &b[4], &b[3], &b[2], &b[1], &b[0]) != 6) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Invalid Bluetooth MAC address");
    }
    BLUETOOTH_ADDRESS addr{};
    for (int i = 0; i < 6; ++i) {
        addr.rgBytes[i] = static_cast<BYTE>(b[i]);
    }

    HMODULE mod = ::LoadLibraryW(L"bthprops.cpl");
    if (!mod) {
        return status_from_last_error("LoadLibrary(bthprops.cpl)");
    }
    using RemoveFn = DWORD(WINAPI*)(const BLUETOOTH_ADDRESS*);
    auto remove_fn = reinterpret_cast<RemoveFn>(::GetProcAddress(mod, "BluetoothRemoveDevice"));
    if (!remove_fn) {
        ::FreeLibrary(mod);
        return Status::error(ErrorCode::NotSupported, ERROR_PROC_NOT_FOUND, "BluetoothRemoveDevice not available");
    }
    DWORD err = remove_fn(&addr);
    ::FreeLibrary(mod);
    if (err != ERROR_SUCCESS) {
        return Status::error(win::map_win32_error(err), err,
                             std::string("BluetoothRemoveDevice: ") + win::format_win32_error(err));
    }
    return Status::success();
}

namespace {

std::string guid_to_string(const GUID& g) {
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  g.Data1, g.Data2, g.Data3,
                  g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
                  g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return buf;
}

bool parse_guid_string(const std::string& s, GUID& out) {
    unsigned long d1 = 0;
    unsigned int d2 = 0, d3 = 0;
    unsigned int d4[8]{};
    if (std::sscanf(s.c_str(), "%8lx-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x",
                    &d1, &d2, &d3, &d4[0], &d4[1], &d4[2], &d4[3], &d4[4], &d4[5], &d4[6], &d4[7]) != 11) {
        return false;
    }
    out.Data1 = d1;
    out.Data2 = static_cast<unsigned short>(d2);
    out.Data3 = static_cast<unsigned short>(d3);
    for (int i = 0; i < 8; ++i) out.Data4[i] = static_cast<unsigned char>(d4[i]);
    return true;
}

// Windows 10/11 Power Mode (Overlay Scheme) APIs in powrprof.dll
using PowerGetActualOverlaySchemeFn = DWORD(WINAPI*)(GUID* ActualOverlayGuid);
using PowerGetEffectiveOverlaySchemeFn = DWORD(WINAPI*)(GUID* EffectiveOverlayGuid);
using PowerSetActiveOverlaySchemeFn = DWORD(WINAPI*)(GUID OverlaySchemeGuid);

constexpr GUID kBalancedSchemeGuid = {
    0x381b4222, 0xf694, 0x41f0, {0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e}};
constexpr GUID kOverlayBestEfficiencyGuid = {
    0x961cc777, 0x2547, 0x4f9d, {0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a}};
constexpr GUID kOverlayBalancedGuid = {
    0x00000000, 0x0000, 0x0000, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
constexpr GUID kOverlayBestPerformanceGuid = {
    0xded574b5, 0x45a0, 0x4f42, {0x87, 0x37, 0x46, 0x34, 0x5c, 0x09, 0xc2, 0x38}};

struct PowerOverlayApi {
    PowerGetActualOverlaySchemeFn get_actual = nullptr;
    PowerGetEffectiveOverlaySchemeFn get_effective = nullptr;
    PowerSetActiveOverlaySchemeFn set_active = nullptr;

    static const PowerOverlayApi& instance() {
        static const PowerOverlayApi api = []() {
            PowerOverlayApi out{};
            HMODULE mod = ::GetModuleHandleW(L"powrprof.dll");
            if (!mod) mod = ::LoadLibraryW(L"powrprof.dll");
            if (mod) {
                out.get_actual = reinterpret_cast<PowerGetActualOverlaySchemeFn>(
                    ::GetProcAddress(mod, "PowerGetActualOverlayScheme"));
                out.get_effective = reinterpret_cast<PowerGetEffectiveOverlaySchemeFn>(
                    ::GetProcAddress(mod, "PowerGetEffectiveOverlayScheme"));
                out.set_active = reinterpret_cast<PowerSetActiveOverlaySchemeFn>(
                    ::GetProcAddress(mod, "PowerSetActiveOverlayScheme"));
            }
            return out;
        }();
        return api;
    }

    bool available() const noexcept {
        return (get_actual != nullptr || get_effective != nullptr) && set_active != nullptr;
    }

    bool query_active(GUID& out) const noexcept {
        if (get_actual && get_actual(&out) == ERROR_SUCCESS) return true;
        if (get_effective && get_effective(&out) == ERROR_SUCCESS) return true;
        return false;
    }
};

} // namespace

std::vector<SystemController::PowerPlanInfo> SystemController::list_power_plans() {
    std::vector<PowerPlanInfo> plans;
    GUID* active_guid = nullptr;
    GUID active_val{};
    bool has_active = false;
    if (::PowerGetActiveScheme(nullptr, &active_guid) == ERROR_SUCCESS && active_guid) {
        active_val = *active_guid;
        has_active = true;
        ::LocalFree(active_guid);
    }

    for (ULONG idx = 0; ; ++idx) {
        GUID scheme{};
        DWORD sz = sizeof(scheme);
        DWORD rc = ::PowerEnumerate(nullptr, nullptr, nullptr, ACCESS_SCHEME, idx,
                                    reinterpret_cast<UCHAR*>(&scheme), &sz);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) break;

        DWORD name_bytes = 0;
        ::PowerReadFriendlyName(nullptr, &scheme, nullptr, nullptr, nullptr, &name_bytes);
        std::string friendly;
        if (name_bytes >= sizeof(wchar_t)) {
            std::vector<wchar_t> wbuf(name_bytes / sizeof(wchar_t) + 1, L'\0');
            if (::PowerReadFriendlyName(nullptr, &scheme, nullptr, nullptr,
                                        reinterpret_cast<UCHAR*>(wbuf.data()), &name_bytes) == ERROR_SUCCESS) {
                friendly = win::wide_to_utf8(wbuf.data());
            }
        }
        PowerPlanInfo info;
        info.guid = guid_to_string(scheme);
        info.name = friendly.empty() ? info.guid : std::move(friendly);
        info.active = has_active && (::IsEqualGUID(scheme, active_val) != FALSE);
        plans.push_back(std::move(info));
    }

    // On Windows 11 (and Modern Standby / single-scheme systems), PowerEnumerate only exposes
    // the single "Balanced" scheme while Windows Settings controls the 3 Power Mode overlays
    // (Best power efficiency / Balanced / Best performance). Expose those 3 modes directly.
    if (plans.size() <= 1) {
        const auto& overlay_api = PowerOverlayApi::instance();
        GUID active_overlay{};
        if (overlay_api.available() && overlay_api.query_active(active_overlay)) {
            const bool is_eff = (::IsEqualGUID(active_overlay, kOverlayBestEfficiencyGuid) != FALSE);
            const bool is_perf = (::IsEqualGUID(active_overlay, kOverlayBestPerformanceGuid) != FALSE);
            const bool is_bal = (!is_eff && !is_perf);

            std::vector<PowerPlanInfo> overlay_plans;
            overlay_plans.reserve(3);
            overlay_plans.push_back(PowerPlanInfo{
                "overlay:" + guid_to_string(kOverlayBestEfficiencyGuid),
                KTMT("Best power efficiency"),
                is_eff
            });
            overlay_plans.push_back(PowerPlanInfo{
                "overlay:" + guid_to_string(kOverlayBalancedGuid),
                KTMT("Balanced"),
                is_bal
            });
            overlay_plans.push_back(PowerPlanInfo{
                "overlay:" + guid_to_string(kOverlayBestPerformanceGuid),
                KTMT("Best performance"),
                is_perf
            });
            return overlay_plans;
        }
    }

    return plans;
}

Status SystemController::set_active_power_plan(const std::string& guid) {
    if (guid.rfind("overlay:", 0) == 0) {
        GUID g{};
        if (!parse_guid_string(guid.substr(8), g)) {
            return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Invalid power mode GUID");
        }
        const auto& overlay_api = PowerOverlayApi::instance();
        if (!overlay_api.available()) {
            return Status::error(ErrorCode::NotSupported, ERROR_NOT_SUPPORTED, "Power overlay API unavailable");
        }
        // Power overlays apply on top of the Balanced base scheme.
        GUID* active_guid = nullptr;
        if (::PowerGetActiveScheme(nullptr, &active_guid) == ERROR_SUCCESS && active_guid) {
            const bool is_balanced = (::IsEqualGUID(*active_guid, kBalancedSchemeGuid) != FALSE);
            ::LocalFree(active_guid);
            if (!is_balanced) {
                ::PowerSetActiveScheme(nullptr, &kBalancedSchemeGuid);
            }
        }
        DWORD rc = overlay_api.set_active(g);
        if (rc != ERROR_SUCCESS) {
            return Status::error(win::map_win32_error(rc), rc,
                                 std::string("PowerSetActiveOverlayScheme: ") + win::format_win32_error(rc));
        }
        return Status::success();
    }

    GUID g{};
    if (!parse_guid_string(guid, g)) {
        return Status::error(ErrorCode::InvalidArgument, ERROR_INVALID_PARAMETER, "Invalid power plan GUID");
    }
    DWORD rc = ::PowerSetActiveScheme(nullptr, &g);
    if (rc != ERROR_SUCCESS) {
        return Status::error(win::map_win32_error(rc), rc,
                             std::string("PowerSetActiveScheme: ") + win::format_win32_error(rc));
    }
    return Status::success();
}

bool SystemController::enable_debug_privilege() noexcept {
    return win::enable_debug_privilege();
}

bool SystemController::is_elevated() noexcept {
    return win::is_process_elevated();
}

} // namespace ktm
