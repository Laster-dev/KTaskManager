#include "ktm/user_collector.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>
#include <Windows.h>
#include <sddl.h>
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

// Account SID of a session user. The Users page keys the account picture by SID.
std::string resolve_user_sid(const std::string& domain, const std::string& user) {
    if (user.empty()) return {};
    const std::wstring wuser = win::utf8_to_wide(user);
    const std::wstring waccount = domain.empty() ? wuser : (win::utf8_to_wide(domain) + L"\\" + wuser);

    auto lookup_local = [](const std::wstring& acct) -> std::string {
        DWORD sid_size = 0;
        DWORD dom_size = 0;
        SID_NAME_USE use = SidTypeUnknown;
        ::LookupAccountNameW(nullptr, acct.c_str(), nullptr, &sid_size, nullptr, &dom_size, &use);
        if (::GetLastError() != ERROR_INSUFFICIENT_BUFFER || sid_size == 0) {
            return {};
        }
        std::vector<uint8_t> sid_buf(sid_size);
        std::vector<wchar_t> dom_buf(static_cast<std::size_t>(dom_size) + 1, L'\0');
        if (!::LookupAccountNameW(nullptr, acct.c_str(), sid_buf.data(), &sid_size,
                                 dom_buf.data(), &dom_size, &use)) {
            return {};
        }
        LPWSTR sid_str = nullptr;
        if (!::ConvertSidToStringSidW(reinterpret_cast<PSID>(sid_buf.data()), &sid_str) || !sid_str) {
            return {};
        }
        std::string out = win::wide_to_utf8(sid_str);
        ::LocalFree(sid_str);
        return out;
    };

    if (std::string sid = lookup_local(waccount); !sid.empty()) {
        return sid;
    }
    return domain.empty() ? std::string{} : lookup_local(wuser);
}

// Picture list the shell keeps: HKLM\...\AccountPicture\Users\<SID>\Image32..Image1080.
const wchar_t* const kAccountPictureKey =
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\AccountPicture\\Users";

std::string query_account_picture(const std::string& sid, const wchar_t* value_name) {
    if (sid.empty()) return {};
    const std::wstring subkey = std::wstring(kAccountPictureKey) + L"\\" + win::utf8_to_wide(sid);
    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS || !key) {
        return {};
    }
    wchar_t buf[1024]{};
    DWORD bytes = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    std::string out;
    if (::RegQueryValueExW(key, value_name, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bytes) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && bytes >= sizeof(wchar_t)) {
        buf[bytes / sizeof(wchar_t)] = L'\0';
        wchar_t expanded[1024]{};
        DWORD n = ::ExpandEnvironmentStringsW(buf, expanded, 1024);
        const wchar_t* path = (n > 0 && n <= 1024) ? expanded : buf;
        if (::GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
            out = win::wide_to_utf8(path);
        }
    }
    ::RegCloseKey(key);
    return out;
}

std::string resolve_avatar_path(const std::string& sid) {
    // Same order the shell uses for the small list avatar: a 96 px tile is crisp
    // at every DPI the list is drawn at, then fall back to the other stored sizes.
    static const wchar_t* const kSizes[] = {L"Image96", L"Image192", L"Image48", L"Image32", L"Image240", L"Image448"};
    for (const wchar_t* name : kSizes) {
        if (std::string p = query_account_picture(sid, name); !p.empty()) {
            return p;
        }
    }
    return {};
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
        info.session_name = query_wts_string(sid, WTSWinStationName);
        info.state = map_wts_state(sessions[i].State);
        info.sid = resolve_user_sid(info.domain, info.user_name);
        info.avatar_path = resolve_avatar_path(info.sid);

        session_to_idx[sid] = out_users.size();
        out_users.push_back(std::move(info));
    }
    ::WTSFreeMemory(sessions);

    // Aggregate process metrics into their respective user sessions
    std::unordered_map<uint32_t, double> engine_best;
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
        u.disk_bytes_per_sec += p.disk_io_bytes_per_sec;
        u.network_bytes_per_sec += p.network_bytes_per_sec;
        u.gpu_percent += p.gpu_percent;
        if (!p.gpu_engine.empty() && p.gpu_percent > 0.0 &&
            p.gpu_percent > engine_best[u.session_id]) {
            engine_best[u.session_id] = p.gpu_percent;
            u.gpu_engine = p.gpu_engine;
        }
        u.process_pids.push_back(p.pid);
    }

    for (auto& u : out_users) {
        if (u.cpu_percent > 100.0) {
            u.cpu_percent = 100.0;
        }
        if (u.gpu_percent > 100.0) {
            u.gpu_percent = 100.0;
        }
    }
}

} // namespace ktm
