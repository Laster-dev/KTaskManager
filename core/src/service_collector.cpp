#include "ktm/service_collector.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <Windows.h>

namespace ktm {

namespace {

ServiceState map_service_state(DWORD state) noexcept {
    switch (state) {
        case SERVICE_STOPPED: return ServiceState::Stopped;
        case SERVICE_START_PENDING: return ServiceState::StartPending;
        case SERVICE_STOP_PENDING: return ServiceState::StopPending;
        case SERVICE_RUNNING: return ServiceState::Running;
        case SERVICE_CONTINUE_PENDING: return ServiceState::ContinuePending;
        case SERVICE_PAUSE_PENDING: return ServiceState::PausePending;
        case SERVICE_PAUSED: return ServiceState::Paused;
        default: return ServiceState::Unknown;
    }
}

std::string query_svchost_group(const std::wstring& service_name) {
    std::wstring subkey = L"SYSTEM\\CurrentControlSet\\Services\\" + service_name;
    win::UniqueRegKey key;
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey.c_str(), 0, KEY_READ, key.put()) != ERROR_SUCCESS) {
        return {};
    }
    wchar_t buf[512]{};
    DWORD bytes = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    if (::RegQueryValueExW(key.get(), L"ImagePath", nullptr, &type,
                           reinterpret_cast<LPBYTE>(buf), &bytes) != ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ)) {
        return {};
    }
    buf[bytes / sizeof(wchar_t)] = L'\0';
    std::string img = win::wide_to_utf8(buf);
    std::string lower = win::to_lower_ascii(img);
    if (lower.find("svchost.exe") == std::string::npos) {
        return {};
    }
    auto kpos = lower.find("-k ");
    if (kpos == std::string::npos) {
        return {};
    }
    std::size_t start = kpos + 3;
    while (start < img.size() && img[start] == ' ') {
        ++start;
    }
    std::size_t end = start;
    while (end < img.size() && img[end] != ' ') {
        ++end;
    }
    return img.substr(start, end - start);
}

} // namespace

void ServiceCollector::collect(std::vector<ServiceInfo>& out_services) {
    out_services.clear();

    win::UniqueServiceHandle scm(::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE));
    if (!scm) {
        return;
    }

    DWORD bytes_needed = 0;
    DWORD services_returned = 0;
    DWORD resume_handle = 0;
    constexpr DWORD kServiceTypeMask = SERVICE_WIN32 | 0x00000080u; // Exact Taskmgr _EnumerateServices: 0xB0 (SERVICE_WIN32 | SERVICE_USERSERVICE_INSTANCE)
    ::EnumServicesStatusExW(
        scm.get(),
        SC_ENUM_PROCESS_INFO,
        kServiceTypeMask,
        SERVICE_STATE_ALL,
        nullptr,
        0,
        &bytes_needed,
        &services_returned,
        &resume_handle,
        nullptr);

    if (bytes_needed == 0) {
        return;
    }

    std::vector<uint8_t> buf(bytes_needed);
    if (!::EnumServicesStatusExW(
            scm.get(),
            SC_ENUM_PROCESS_INFO,
            kServiceTypeMask,
            SERVICE_STATE_ALL,
            buf.data(),
            bytes_needed,
            &bytes_needed,
            &services_returned,
            &resume_handle,
            nullptr)) {
        return;
    }

    const auto* entries = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
    out_services.reserve(services_returned);

    for (DWORD i = 0; i < services_returned; ++i) {
        ServiceInfo info;
        std::wstring wname = entries[i].lpServiceName ? entries[i].lpServiceName : L"";
        info.name = win::wide_to_utf8(wname);
        info.display_name = entries[i].lpDisplayName ? win::wide_to_utf8(entries[i].lpDisplayName) : info.name;
        info.description = info.display_name;
        info.pid = entries[i].ServiceStatusProcess.dwProcessId;
        info.state = map_service_state(entries[i].ServiceStatusProcess.dwCurrentState);
        info.service_type = entries[i].ServiceStatusProcess.dwServiceType;

        auto cache_it = meta_cache_.find(info.name);
        if (cache_it == meta_cache_.end()) {
            StaticServiceMeta meta;
            meta.group = query_svchost_group(wname);
            cache_it = meta_cache_.emplace(info.name, std::move(meta)).first;
        }
        info.group = cache_it->second.group;

        out_services.push_back(std::move(info));
    }

    std::sort(out_services.begin(), out_services.end(),
              [](const ServiceInfo& a, const ServiceInfo& b) {
                  return win::to_lower_ascii(a.name) < win::to_lower_ascii(b.name);
              });
}

} // namespace ktm
