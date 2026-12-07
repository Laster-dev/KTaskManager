#include "ktm/user_collector.hpp"
#include "ktm/win_utils.hpp"

#include <unordered_map>
#include <Windows.h>
#include <WtsApi32.h>

namespace ktm {

namespace {

UserSessionState map_wts_state(WTS_CONNECTSTATE_CLASS s) noexcept {
    switch (s) {
        case WTSActive: return UserSessionState::Active;
        case WTSConnected: return UserSessionState::Connected;
        case WTSDisconnected: return UserSessionState::Disconnected;
        case WTSIdle: return UserSessionState::Idle;
        default: return UserSessionState::Unknown;
    }
}

std::string query_wts_string(DWORD session_id, WTS_INFO_CLASS info_class) {
    LPWSTR buf = nullptr;
    DWORD bytes = 0;
    if (!::WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session_id, info_class, &buf, &bytes) || !buf) {
        return {};
    }
    std::string res = win::wide_to_utf8(buf);
    ::WTSFreeMemory(buf);
    return res;
}

} // namespace

void UserCollector::collect(
    const std::vector<ProcessInfo>& processes,
    std::vector<UserSessionInfo>& out_users) {
    out_users.clear();

    PWTS_SESSION_INFOW sessions = nullptr;
    DWORD count = 0;
    if (!::WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count) || !sessions) {
        return;
    }

    std::unordered_map<uint32_t, std::size_t> session_to_idx;
    for (DWORD i = 0; i < count; ++i) {
        const DWORD sid = sessions[i].SessionId;
        std::string user = query_wts_string(sid, WTSUserName);
        if (user.empty()) {
            continue; // Skip Session 0 Services / listener sessions without logged-on user
        }
        UserSessionInfo info;
        info.session_id = sid;
        info.user_name = std::move(user);
        info.domain = query_wts_string(sid, WTSDomainName);
        info.client_name = query_wts_string(sid, WTSClientName);
        info.state = map_wts_state(sessions[i].State);

        session_to_idx[sid] = out_users.size();
        out_users.push_back(std::move(info));
    }
    ::WTSFreeMemory(sessions);

    // Aggregate process metrics into their respective user sessions
    for (const auto& p : processes) {
        if (p.pid == 0) {
            continue;
        }
        auto it = session_to_idx.find(p.session_id);
        if (it == session_to_idx.end()) {
            continue;
        }
        auto& u = out_users[it->second];
        u.cpu_percent += p.cpu_percent;
        u.memory_bytes += p.private_working_set_bytes;
        u.disk_bytes_per_sec += p.disk_total_bytes_per_sec;
        u.network_bytes_per_sec += p.network_bytes_per_sec;
        u.process_pids.push_back(p.pid);
    }

    for (auto& u : out_users) {
        if (u.cpu_percent > 100.0) {
            u.cpu_percent = 100.0;
        }
    }
}

} // namespace ktm
