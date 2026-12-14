#include "ktm/network_monitor.hpp"

#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include <Windows.h>
#include <evntcons.h>
#include <evntrace.h>

namespace ktm {

namespace {

// NT Kernel Logger TCP/IP & UDP/IP MOF event GUIDs
// TcpIpGuid: {9A280AC0-C8E0-11D1-84E2-00C04FB998A2}
constexpr GUID kTcpIpGuid = {
    0x9a280ac0, 0xc8e0, 0x11d1, {0x84, 0xe2, 0x00, 0xc0, 0x4f, 0xb9, 0x98, 0xa2}};
// UdpIpGuid: {BF3A50C5-A9C9-4988-A005-2DF0B7C80F80}
constexpr GUID kUdpIpGuid = {
    0xbf3a50c5, 0xa9c9, 0x4988, {0xa0, 0x05, 0x2d, 0xf0, 0xb7, 0xc8, 0x0f, 0x80}};
// SystemTraceControlGuid: {9E814AAD-3204-11D2-9A82-006008A86939}
constexpr GUID kSystemTraceControlGuid = {
    0x9e814aad, 0x3204, 0x11d2, {0x9a, 0x82, 0x00, 0x60, 0x08, 0xa8, 0x69, 0x39}};
// DiskIoGuid: {3D6FA8D4-FE05-11D0-9DDA-00C04FD7BA7C}
constexpr GUID kDiskIoGuid = {
    0x3d6fa8d4, 0xfe05, 0x11d0, {0x9d, 0xda, 0x00, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};

constexpr wchar_t kSessionName[] = L"KTaskManagerNetTrace";

#pragma pack(push, 1)
struct NetEventPrefix {
    uint32_t pid;
    uint32_t size;
};
#pragma pack(pop)

} // namespace

struct ProcessNetworkMonitor::Impl {
    std::atomic<bool> active{false};
    std::mutex lifecycle_mutex;
    TRACEHANDLE session_handle = 0;
    TRACEHANDLE trace_handle = INVALID_PROCESSTRACE_HANDLE;
    std::thread consumer_thread;

    std::mutex data_mutex;
    struct PidCounters {
        uint64_t send_bytes = 0;
        uint64_t recv_bytes = 0;
        uint64_t disk_bytes = 0;
    };
    std::unordered_map<uint32_t, PidCounters> accum;

    static void WINAPI event_record_callback(PEVENT_RECORD record) {
        if (!record || !record->UserContext || !record->UserData) {
            return;
        }
        auto* self = static_cast<Impl*>(record->UserContext);
        const GUID& g = record->EventHeader.ProviderId;

        // DiskIo MOF event: DiskNumber, IrpFlags, TransferSize, ResponseTime, ...
        // Opcodes: 10 = Read, 11 = Write. TransferSize sits at offset 8.
        if (std::memcmp(&g, &kDiskIoGuid, sizeof(GUID)) == 0) {
            const UCHAR op = record->EventHeader.EventDescriptor.Opcode;
            if ((op == 10 || op == 11) && record->UserDataLength >= 12) {
                uint32_t transfer = 0;
                std::memcpy(&transfer, static_cast<const uint8_t*>(record->UserData) + 8, sizeof(transfer));
                const uint32_t pid = record->EventHeader.ProcessId;
                if (pid != 0 && transfer != 0) {
                    std::lock_guard<std::mutex> lock(self->data_mutex);
                    self->accum[pid].disk_bytes += transfer;
                }
            }
            return;
        }

        if (record->UserDataLength < sizeof(NetEventPrefix)) {
            return;
        }
        const bool is_tcp = (std::memcmp(&g, &kTcpIpGuid, sizeof(GUID)) == 0);
        const bool is_udp = (!is_tcp && std::memcmp(&g, &kUdpIpGuid, sizeof(GUID)) == 0);
        if (!is_tcp && !is_udp) {
            return;
        }

        const UCHAR op = record->EventHeader.EventDescriptor.Opcode;
        // Opcodes: 10=SendIPv4, 11=RecvIPv4, 26=SendIPv6, 27=RecvIPv6
        const bool is_send = (op == 10 || op == 26);
        const bool is_recv = (op == 11 || op == 27);
        if (!is_send && !is_recv) {
            return;
        }

        NetEventPrefix prefix{};
        std::memcpy(&prefix, record->UserData, sizeof(prefix));
        if (prefix.pid == 0 || prefix.size == 0) {
            return;
        }

        std::lock_guard<std::mutex> lock(self->data_mutex);
        auto& c = self->accum[prefix.pid];
        if (is_send) {
            c.send_bytes += prefix.size;
        } else {
            c.recv_bytes += prefix.size;
        }
    }

    bool start_trace() {
        std::lock_guard<std::mutex> lock(lifecycle_mutex);
        if (active.load(std::memory_order_acquire)) {
            return true;
        }
        // If an earlier consumer_thread exited externally (e.g. session stopped outside), join it first.
        if (consumer_thread.joinable()) {
            consumer_thread.join();
        }
        if (trace_handle != INVALID_PROCESSTRACE_HANDLE) {
            ::CloseTrace(trace_handle);
            trace_handle = INVALID_PROCESSTRACE_HANDLE;
        }

        const std::size_t prop_size = sizeof(EVENT_TRACE_PROPERTIES) + sizeof(kSessionName) + 64;
        std::vector<uint8_t> prop_buf(prop_size, 0);
        auto* props = reinterpret_cast<PEVENT_TRACE_PROPERTIES>(prop_buf.data());
        props->Wnode.BufferSize = static_cast<ULONG>(prop_size);
        props->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
        props->Wnode.ClientContext = 1; // QPC clock
        props->LogFileMode = EVENT_TRACE_REAL_TIME_MODE | EVENT_TRACE_SYSTEM_LOGGER_MODE;
        props->EnableFlags = EVENT_TRACE_FLAG_NETWORK_TCPIP | EVENT_TRACE_FLAG_DISK_IO;
        props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);

        // Stop any stale session with the same name first
        ::ControlTraceW(0, kSessionName, props, EVENT_TRACE_CONTROL_STOP);

        std::memset(prop_buf.data(), 0, prop_size);
        props->Wnode.BufferSize = static_cast<ULONG>(prop_size);
        props->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
        props->Wnode.ClientContext = 1;
        props->LogFileMode = EVENT_TRACE_REAL_TIME_MODE | EVENT_TRACE_SYSTEM_LOGGER_MODE;
        props->EnableFlags = EVENT_TRACE_FLAG_NETWORK_TCPIP | EVENT_TRACE_FLAG_DISK_IO;
        props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);

        ULONG rc = ::StartTraceW(&session_handle, kSessionName, props);
        if (rc != ERROR_SUCCESS) {
            session_handle = 0;
            return false;
        }

        EVENT_TRACE_LOGFILEW logfile{};
        logfile.LoggerName = const_cast<LPWSTR>(kSessionName);
        logfile.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
        logfile.EventRecordCallback = &Impl::event_record_callback;
        logfile.Context = this;

        trace_handle = ::OpenTraceW(&logfile);
        if (trace_handle == INVALID_PROCESSTRACE_HANDLE) {
            ::ControlTraceW(session_handle, kSessionName, props, EVENT_TRACE_CONTROL_STOP);
            session_handle = 0;
            return false;
        }

        active.store(true, std::memory_order_release);
        const TRACEHANDLE local_trace = trace_handle;
        consumer_thread = std::thread([this, local_trace]() {
            TRACEHANDLE h = local_trace;
            ::ProcessTrace(&h, 1, nullptr, nullptr);
            active.store(false, std::memory_order_release);
        });
        return true;
    }

    void stop_trace() {
        std::lock_guard<std::mutex> lock(lifecycle_mutex);
        // Stop the ETW session FIRST so ProcessTrace() unblocks immediately
        if (session_handle != 0) {
            const std::size_t prop_size = sizeof(EVENT_TRACE_PROPERTIES) + sizeof(kSessionName) + 64;
            std::vector<uint8_t> prop_buf(prop_size, 0);
            auto* props = reinterpret_cast<PEVENT_TRACE_PROPERTIES>(prop_buf.data());
            props->Wnode.BufferSize = static_cast<ULONG>(prop_size);
            props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
            ::ControlTraceW(session_handle, kSessionName, props, EVENT_TRACE_CONTROL_STOP);
            session_handle = 0;
        }
        if (trace_handle != INVALID_PROCESSTRACE_HANDLE) {
            ::CloseTrace(trace_handle);
            trace_handle = INVALID_PROCESSTRACE_HANDLE;
        }
        if (consumer_thread.joinable()) {
            consumer_thread.join();
        }
        active.store(false, std::memory_order_release);
    }

    ~Impl() {
        stop_trace();
    }
};

ProcessNetworkMonitor::ProcessNetworkMonitor() : impl_(std::make_unique<Impl>()) {}
ProcessNetworkMonitor::~ProcessNetworkMonitor() = default;

bool ProcessNetworkMonitor::start() {
    return impl_->start_trace();
}

void ProcessNetworkMonitor::stop() {
    impl_->stop_trace();
}

bool ProcessNetworkMonitor::is_active() const noexcept {
    return impl_->active.load(std::memory_order_acquire);
}

std::unordered_map<uint32_t, ProcessNetworkRate> ProcessNetworkMonitor::sample_rates(double delta_sec) {
    std::unordered_map<uint32_t, Impl::PidCounters> drained;
    {
        std::lock_guard<std::mutex> lock(impl_->data_mutex);
        drained.swap(impl_->accum);
    }

    std::unordered_map<uint32_t, ProcessNetworkRate> rates;
    if (delta_sec <= 0.0 || drained.empty()) {
        return rates;
    }
    rates.reserve(drained.size());
    for (const auto& [pid, c] : drained) {
        ProcessNetworkRate r;
        r.send_bytes_per_sec = static_cast<double>(c.send_bytes) / delta_sec;
        r.recv_bytes_per_sec = static_cast<double>(c.recv_bytes) / delta_sec;
        r.total_bytes_per_sec = r.send_bytes_per_sec + r.recv_bytes_per_sec;
        r.disk_bytes_per_sec = static_cast<double>(c.disk_bytes) / delta_sec;
        rates.emplace(pid, r);
    }
    return rates;
}

} // namespace ktm
