#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <hvsocket.h>
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include "ktm/wsl_manager.hpp"
#include "ktm/win_utils.hpp"
#include "wsl_agent_bin.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <thread>
#include <unordered_set>

namespace ktm {

namespace {

constexpr unsigned int kWslVsockPort = 50050;

// {00000000-facb-11e6-bd58-64006a7986d3}
constexpr GUID kHvVsockTemplate = {
    0x00000000, 0xfacb, 0x11e6, {0xbd, 0x58, 0x64, 0x00, 0x6a, 0x79, 0x86, 0xd3}
};

struct WsaInitOnce {
    WsaInitOnce() {
        WSADATA wsa{};
        (void)::WSAStartup(MAKEWORD(2, 2), &wsa);
    }
};

void ensure_wsa() {
    static WsaInitOnce s_wsa;
    (void)s_wsa;
}

bool parse_guid_str(const std::string& s, GUID& out) {
    if (s.size() < 36) return false;
    std::wstring ws(s.begin(), s.end());
    if (ws.front() != L'{') ws = L"{" + ws + L"}";
    // CLSIDFromString works for standard GUID format without linking ole32 if we parse manually,
    // so parse manually to avoid any extra DLL dependencies.
    unsigned long d1 = 0;
    unsigned int d2 = 0, d3 = 0;
    unsigned int d4[8]{};
    const char* p = s.c_str();
    if (*p == '{') ++p;
    if (std::sscanf(p, "%8lx-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x",
                    &d1, &d2, &d3,
                    &d4[0], &d4[1], &d4[2], &d4[3], &d4[4], &d4[5], &d4[6], &d4[7]) != 11) {
        return false;
    }
    out.Data1 = static_cast<unsigned long>(d1);
    out.Data2 = static_cast<unsigned short>(d2);
    out.Data3 = static_cast<unsigned short>(d3);
    for (int i = 0; i < 8; ++i) out.Data4[i] = static_cast<unsigned char>(d4[i]);
    return true;
}

using PfnHcsCreateOperation = void*(WINAPI*)(void* context, void* callback);
using PfnHcsEnumerateComputeSystems = HRESULT(WINAPI*)(PCWSTR query, void* operation);
using PfnHcsWaitForOperationResult = HRESULT(WINAPI*)(void* operation, DWORD timeout_ms, PWSTR* result_doc);
using PfnHcsCloseOperation = void(WINAPI*)(void* operation);

bool query_wsl2_vm_guid(GUID& out_guid, std::string& err_out) {
    HMODULE hcs = ::LoadLibraryW(L"computecore.dll");
    if (!hcs) {
        err_out = "computecore.dll unavailable";
        return false;
    }
    struct ModuleGuard {
        HMODULE mod;
        ~ModuleGuard() { if (mod) ::FreeLibrary(mod); }
    } hcs_guard{hcs};
    auto fn_create = reinterpret_cast<PfnHcsCreateOperation>(::GetProcAddress(hcs, "HcsCreateOperation"));
    auto fn_enum = reinterpret_cast<PfnHcsEnumerateComputeSystems>(::GetProcAddress(hcs, "HcsEnumerateComputeSystems"));
    auto fn_wait = reinterpret_cast<PfnHcsWaitForOperationResult>(::GetProcAddress(hcs, "HcsWaitForOperationResult"));
    auto fn_close = reinterpret_cast<PfnHcsCloseOperation>(::GetProcAddress(hcs, "HcsCloseOperation"));
    if (!fn_create || !fn_enum || !fn_wait || !fn_close) {
        err_out = "HCS API missing";
        return false;
    }

    void* op = fn_create(nullptr, nullptr);
    if (!op) {
        err_out = "HcsCreateOperation failed";
        return false;
    }

    HRESULT hr = fn_enum(L"{}", op);
    PWSTR doc_w = nullptr;
    HRESULT hr_wait = SUCCEEDED(hr) ? fn_wait(op, 2500, &doc_w) : hr;
    std::string doc;
    if (doc_w) {
        doc = win::wide_to_utf8(doc_w);
        ::LocalFree(doc_w);
    }
    fn_close(op);

    if (FAILED(hr_wait)) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "HCS enum failed: 0x%08lX", static_cast<unsigned long>(hr_wait));
        err_out = buf;
        return false;
    }

    // Parse JSON array objects with brace-depth tracking looking for WSL VM
    size_t pos = 0;
    while (pos < doc.size()) {
        size_t start = doc.find('{', pos);
        if (start == std::string::npos) break;
        int depth = 0;
        bool in_str = false;
        bool esc = false;
        size_t end = start;
        for (; end < doc.size(); ++end) {
            char c = doc[end];
            if (in_str) {
                if (esc) { esc = false; }
                else if (c == '\\') { esc = true; }
                else if (c == '"') { in_str = false; }
                continue;
            }
            if (c == '"') { in_str = true; continue; }
            if (c == '{') { ++depth; }
            else if (c == '}') {
                --depth;
                if (depth == 0) break;
            }
        }
        if (depth != 0 || end >= doc.size()) break;
        const std::string obj = doc.substr(start, end - start + 1);
        pos = end + 1;

        const bool is_wsl =
            obj.find("\"Owner\":\"WSL\"") != std::string::npos ||
            obj.find("\"Owner\": \"WSL\"") != std::string::npos ||
            obj.find("\"RuntimeOsType\":\"Linux\"") != std::string::npos ||
            obj.find("\"RuntimeOsType\": \"Linux\"") != std::string::npos;
        if (!is_wsl) continue;

        auto id_pos = obj.find("\"Id\"");
        if (id_pos == std::string::npos) continue;
        auto colon = obj.find(':', id_pos);
        if (colon == std::string::npos) continue;
        auto q1 = obj.find('"', colon + 1);
        if (q1 == std::string::npos) continue;
        auto q2 = obj.find('"', q1 + 1);
        if (q2 == std::string::npos) continue;

        const std::string id_str = obj.substr(q1 + 1, q2 - q1 - 1);
        if (parse_guid_str(id_str, out_guid)) {
            return true;
        }
    }

    err_out = "No active WSL2 VM found";
    return false;
}

bool run_wsl_command(const std::wstring& args,
                     const uint8_t* stdin_bytes,
                     size_t stdin_size,
                     std::string* stdout_out,
                     DWORD timeout_ms,
                     DWORD* exit_code_out = nullptr) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE out_read = nullptr, out_write = nullptr;
    HANDLE in_read = nullptr, in_write = nullptr;

    if (stdout_out) {
        if (!::CreatePipe(&out_read, &out_write, &sa, 0)) return false;
        ::SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
    }
    if (stdin_bytes && stdin_size > 0) {
        if (!::CreatePipe(&in_read, &in_write, &sa, 0)) {
            if (out_read) ::CloseHandle(out_read);
            if (out_write) ::CloseHandle(out_write);
            return false;
        }
        ::SetHandleInformation(in_write, HANDLE_FLAG_INHERIT, 0);
    }

    // Build child environment block with WSL_UTF8=1 added
    std::wstring env_block;
    if (LPWCH raw_env = ::GetEnvironmentStringsW()) {
        const wchar_t* p = raw_env;
        while (*p) {
            const size_t len = std::wcslen(p);
            if (_wcsnicmp(p, L"WSL_UTF8=", 9) != 0) {
                env_block.append(p, len + 1);
            }
            p += len + 1;
        }
        ::FreeEnvironmentStringsW(raw_env);
    }
    env_block.append(L"WSL_UTF8=1");
    env_block.push_back(L'\0');
    env_block.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = out_write ? out_write : ::GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = out_write ? out_write : ::GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput = in_read ? in_read : ::GetStdHandle(STD_INPUT_HANDLE);

    std::wstring cmd = L"wsl.exe " + args;
    PROCESS_INFORMATION pi{};
    const BOOL ok = ::CreateProcessW(
        nullptr,
        cmd.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
        env_block.data(),
        nullptr,
        &si,
        &pi);

    if (out_write) ::CloseHandle(out_write);
    if (in_read) ::CloseHandle(in_read);

    if (!ok) {
        if (out_read) ::CloseHandle(out_read);
        if (in_write) ::CloseHandle(in_write);
        return false;
    }

    if (in_write && stdin_bytes && stdin_size > 0) {
        size_t written = 0;
        while (written < stdin_size) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(stdin_size - written, 65536));
            DWORD dw = 0;
            if (!::WriteFile(in_write, stdin_bytes + written, chunk, &dw, nullptr) || dw == 0) break;
            written += dw;
        }
        ::CloseHandle(in_write);
        in_write = nullptr;
    }

    std::string captured;
    std::thread reader_thread;
    if (out_read && stdout_out) {
        reader_thread = std::thread([out_read, &captured]() {
            char buf[4096];
            DWORD nr = 0;
            while (::ReadFile(out_read, buf, sizeof(buf), &nr, nullptr) && nr > 0) {
                captured.append(buf, nr);
            }
        });
    }

    const DWORD wait_rc = ::WaitForSingleObject(pi.hProcess, timeout_ms);
    if (wait_rc == WAIT_TIMEOUT) {
        ::TerminateProcess(pi.hProcess, 1);
        ::WaitForSingleObject(pi.hProcess, 500);
        if (out_read) {
            ::CancelIoEx(out_read, nullptr);
            if (reader_thread.joinable()) {
                ::CancelSynchronousIo(static_cast<HANDLE>(reader_thread.native_handle()));
            }
        }
    }

    DWORD exit_code = 1;
    ::GetExitCodeProcess(pi.hProcess, &exit_code);
    if (exit_code_out) *exit_code_out = exit_code;

    if (out_read) {
        if (reader_thread.joinable()) reader_thread.join();
        ::CloseHandle(out_read);
    }
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);

    if (stdout_out) {
        // Strip NUL bytes in case an older wsl.exe ignored WSL_UTF8=1 and emitted UTF-16LE ASCII
        std::string cleaned;
        cleaned.reserve(captured.size());
        for (unsigned char c : captured) {
            if (c != 0) cleaned.push_back(static_cast<char>(c));
        }
        *stdout_out = std::move(cleaned);
    }
    return wait_rc != WAIT_TIMEOUT;
}

std::string trim_ascii(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

std::string match_distro_prefix(const std::string& hint, const std::vector<WslDistroInfo>& known) {
    if (hint.empty()) return {};
    if (hint == "WSLg") return "WSLg / System";
    for (const auto& d : known) {
        if (d.name == hint) return d.name;
    }
    // kernel comm truncates init-systemd(<distro>) to 15 chars total -> 2+ chars after "init-systemd("
    for (const auto& d : known) {
        if (d.version == 2 && d.is_running && d.name.rfind(hint, 0) == 0) {
            return d.name;
        }
    }
    for (const auto& d : known) {
        if (d.version == 2 && d.name.rfind(hint, 0) == 0) {
            return d.name;
        }
    }
    return hint;
}

} // namespace

WslManager::WslManager() {
    ensure_wsa();
}

WslManager::~WslManager() {
    disconnect();
}

WslProbeResult WslManager::probe_wsl2_status(bool has_vmmem_process) {
    WslProbeResult res;

    if (!has_vmmem_process) {
        HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            if (::Process32FirstW(snap, &pe)) {
                do {
                    if (_wcsicmp(pe.szExeFile, L"vmmem") == 0 ||
                        _wcsicmp(pe.szExeFile, L"vmmem.exe") == 0 ||
                        _wcsicmp(pe.szExeFile, L"vmmemWSL") == 0 ||
                        _wcsicmp(pe.szExeFile, L"vmmemWSL.exe") == 0) {
                        has_vmmem_process = true;
                        break;
                    }
                } while (::Process32NextW(snap, &pe));
            }
            ::CloseHandle(snap);
        }
    }

    HKEY root_key = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Lxss",
                        0, KEY_READ, &root_key) != ERROR_SUCCESS) {
        return res;
    }

    std::string default_guid;
    {
        wchar_t def_buf[128]{};
        DWORD cb = sizeof(def_buf);
        DWORD type = 0;
        if (::RegQueryValueExW(root_key, L"DefaultDistribution", nullptr, &type,
                               reinterpret_cast<LPBYTE>(def_buf), &cb) == ERROR_SUCCESS &&
            type == REG_SZ) {
            default_guid = win::wide_to_utf8(def_buf);
        }
    }

    wchar_t sub_name[128]{};
    for (DWORD idx = 0;; ++idx) {
        DWORD name_len = 128;
        LONG rc = ::RegEnumKeyExW(root_key, idx, sub_name, &name_len, nullptr, nullptr, nullptr, nullptr);
        if (rc != ERROR_SUCCESS) break;

        HKEY sub_key = nullptr;
        if (::RegOpenKeyExW(root_key, sub_name, 0, KEY_READ, &sub_key) != ERROR_SUCCESS) continue;

        wchar_t distro_w[256]{};
        DWORD cb = sizeof(distro_w);
        DWORD type = 0;
        DWORD ver = 0;
        DWORD flags = 0;
        DWORD cb_dw = sizeof(DWORD);

        if (::RegQueryValueExW(sub_key, L"DistributionName", nullptr, &type,
                               reinterpret_cast<LPBYTE>(distro_w), &cb) == ERROR_SUCCESS &&
            type == REG_SZ) {
            cb_dw = sizeof(DWORD);
            if (::RegQueryValueExW(sub_key, L"Version", nullptr, nullptr,
                                   reinterpret_cast<LPBYTE>(&ver), &cb_dw) != ERROR_SUCCESS) {
                ver = 1;
            }
            cb_dw = sizeof(DWORD);
            if (::RegQueryValueExW(sub_key, L"Flags", nullptr, nullptr,
                                   reinterpret_cast<LPBYTE>(&flags), &cb_dw) != ERROR_SUCCESS) {
                flags = 0;
            }

            // On WSL2, Flags bit 3 (0x8) indicates ENABLE_WSL2 even when Version==2.
            const bool is_wsl2 = (ver == 2) && ((flags & 0x8) != 0);
            if (is_wsl2) {
                res.has_wsl2_installed = true;
            }
            wchar_t flavor_w[128]{};
            DWORD cb_flavor = sizeof(flavor_w);
            DWORD type_flavor = 0;
            std::string flavor;
            if (::RegQueryValueExW(sub_key, L"Flavor", nullptr, &type_flavor,
                                   reinterpret_cast<LPBYTE>(flavor_w), &cb_flavor) == ERROR_SUCCESS &&
                type_flavor == REG_SZ) {
                flavor = win::wide_to_utf8(flavor_w);
            }
            WslDistroInfo info;
            info.name = win::wide_to_utf8(distro_w);
            info.flavor = std::move(flavor);
            info.version = is_wsl2 ? 2 : 1;
            info.is_default = (_stricmp(win::wide_to_utf8(sub_name).c_str(), default_guid.c_str()) == 0);
            res.distros.push_back(std::move(info));
        }
        ::RegCloseKey(sub_key);
    }
    ::RegCloseKey(root_key);

    if (!res.has_wsl2_installed || !has_vmmem_process) {
        return res;
    }

    // vmmem / vmmemWSL is active and WSL2 distros exist: query running list without waking stopped distros.
    std::string out;
    DWORD code = 1;
    if (run_wsl_command(L"--list --running --quiet", nullptr, 0, &out, 2000, &code) && code == 0) {
        std::unordered_set<std::string> running_set;
        std::istringstream iss(out);
        std::string line;
        while (std::getline(iss, line)) {
            line = trim_ascii(line);
            if (!line.empty()) running_set.insert(line);
        }
        for (auto& d : res.distros) {
            if (d.version == 2 && running_set.count(d.name)) {
                d.is_running = true;
                res.wsl2_running = true;
            }
        }
    } else if (has_vmmem_process) {
        // vmmemWSL is present even if `wsl --list` timed out or returned non-zero
        res.wsl2_running = true;
    }

    return res;
}

void WslManager::disconnect_locked() {
    SOCKET s = static_cast<SOCKET>(sock_.exchange(static_cast<uintptr_t>(INVALID_SOCKET)));
    if (s != INVALID_SOCKET) {
        ::closesocket(s);
    }
}

void WslManager::disconnect() {
    std::lock_guard<std::mutex> lock(mu_);
    disconnect_locked();
}

bool WslManager::deploy_and_start_agent(std::string& err_out) {
    // Stage version-tagged gzip ELF in %TEMP%\ktm_wsl_agent_<tag>.gz
    wchar_t temp_dir[MAX_PATH]{};
    DWORD n = ::GetTempPathW(MAX_PATH, temp_dir);
    if (n == 0 || n >= MAX_PATH) {
        err_out = "GetTempPathW failed";
        return false;
    }
    const std::wstring tag_w = win::utf8_to_wide(kWslAgentTag);
    const std::wstring gz_win_path = std::wstring(temp_dir) + L"ktm_wsl_agent_" + tag_w + L".gz";

    bool need_write = true;
    {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (::GetFileAttributesExW(gz_win_path.c_str(), GetFileExInfoStandard, &fad) &&
            fad.nFileSizeHigh == 0 && fad.nFileSizeLow == kWslAgentElfGzSize) {
            need_write = false;
        }
    }
    if (need_write) {
        HANDLE hf = ::CreateFileW(gz_win_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf == INVALID_HANDLE_VALUE) {
            err_out = "Failed to stage ktm_wsl_agent.gz";
            return false;
        }
        size_t written = 0;
        while (written < kWslAgentElfGzSize) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(kWslAgentElfGzSize - written, 65536));
            DWORD dw = 0;
            if (!::WriteFile(hf, kWslAgentElfGz + written, chunk, &dw, nullptr) || dw == 0) break;
            written += dw;
        }
        ::CloseHandle(hf);
        if (written != kWslAgentElfGzSize) {
            err_out = "Incomplete write of ktm_wsl_agent.gz";
            return false;
        }
    }

    // Convert Windows path (e.g. C:\Users\...) to /mnt/c/Users/...
    std::string gz_wsl = win::wide_to_utf8(gz_win_path);
    if (gz_wsl.size() >= 2 && gz_wsl[1] == ':') {
        char drv = static_cast<char>(std::tolower(static_cast<unsigned char>(gz_wsl[0])));
        gz_wsl = std::string("/mnt/") + drv + gz_wsl.substr(2);
    }
    for (char& ch : gz_wsl) {
        if (ch == '\\') ch = '/';
    }

    std::string out;
    DWORD code = 1;
    const std::wstring wsl_path_w = win::utf8_to_wide(gz_wsl);
    const std::wstring remote_bin = L"/run/ktm_wsl_agent_" + tag_w;
    // Escape wsl_path_w for Windows CreateProcess double-quoted argv passing and pass it as $1
    // to sh -c so special characters (', ", $, `, \) in %TEMP% are never interpreted by sh.
    std::wstring quoted_wsl_path = L"\"";
    for (wchar_t ch : wsl_path_w) {
        if (ch == L'"') quoted_wsl_path += L"\\\"";
        else quoted_wsl_path.push_back(ch);
    }
    quoted_wsl_path += L"\"";
    const std::wstring script =
        L"--system -u root -- sh -c \""
        L"([ -x '" + remote_bin + L"' ] || ("
        L"rm -f /run/ktm_wsl_agent /run/ktm_wsl_agent_v* && "
        L"gzip -dc \\\"$1\\\" > '" + remote_bin + L".tmp' && "
        L"chmod +x '" + remote_bin + L".tmp' && "
        L"mv -f '" + remote_bin + L".tmp' '" + remote_bin + L"')) && "
        L"'" + remote_bin + L"' --vsock 50050 --daemon\" _ " + quoted_wsl_path;

    if (!run_wsl_command(script, nullptr, 0, &out, 15000, &code)) {
        err_out = "Timed out launching WSL2 agent";
        return false;
    }
    if (code != 0) {
        err_out = out.empty() ? "Failed to launch WSL2 agent in --system" : trim_ascii(out);
        return false;
    }
    return true;
}

bool WslManager::ensure_connected(std::string& err_out) {
    SOCKET existing = static_cast<SOCKET>(sock_.load());
    if (existing != INVALID_SOCKET) return true;

    GUID vm_guid{};
    if (!query_wsl2_vm_guid(vm_guid, err_out)) {
        return false;
    }

    auto try_connect = [&](int connect_timeout_ms) -> SOCKET {
        SOCKET s = ::socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
        if (s == INVALID_SOCKET) return INVALID_SOCKET;

        u_long nb = 1;
        ::ioctlsocket(s, FIONBIO, &nb);

        SOCKADDR_HV addr{};
        addr.Family = AF_HYPERV;
        addr.VmId = vm_guid;
        addr.ServiceId = kHvVsockTemplate;
        addr.ServiceId.Data1 = kWslVsockPort;

        int rc = ::connect(s, reinterpret_cast<const SOCKADDR*>(&addr), sizeof(addr));
        if (rc == SOCKET_ERROR) {
            const int werr = ::WSAGetLastError();
            if (werr != WSAEWOULDBLOCK) {
                ::closesocket(s);
                return INVALID_SOCKET;
            }
            fd_set wfds, efds;
            FD_ZERO(&wfds);
            FD_ZERO(&efds);
            FD_SET(s, &wfds);
            FD_SET(s, &efds);
            timeval tv{};
            tv.tv_sec = connect_timeout_ms / 1000;
            tv.tv_usec = (connect_timeout_ms % 1000) * 1000;
            int sr = ::select(0, nullptr, &wfds, &efds, &tv);
            if (sr <= 0 || !FD_ISSET(s, &wfds)) {
                ::closesocket(s);
                return INVALID_SOCKET;
            }
            int so_err = 0;
            int so_len = sizeof(so_err);
            ::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &so_len);
            if (so_err != 0) {
                ::closesocket(s);
                return INVALID_SOCKET;
            }
        }

        nb = 0;
        ::ioctlsocket(s, FIONBIO, &nb);
        DWORD timeout_ms = 2000;
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
        ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
        return s;
    };

    auto verify_proto = [&](SOCKET candidate) -> bool {
        const char* vcmd = "V\n";
        if (::send(candidate, vcmd, 2, 0) != 2) return false;
        char vbuf[32]{};
        int vn = ::recv(candidate, vbuf, sizeof(vbuf) - 1, 0);
        if (vn <= 0) return false;
        const int ver = std::atoi(vbuf);
        if (ver == kWslAgentProtoVersion) return true;
        // Older agent running: tell it to quit cleanly so we can upgrade
        const char* qcmd = "Q\n";
        (void)::send(candidate, qcmd, 2, 0);
        return false;
    };

    SOCKET s = try_connect(60);
    if (s != INVALID_SOCKET && !verify_proto(s)) {
        ::closesocket(s);
        s = INVALID_SOCKET;
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
    if (s == INVALID_SOCKET) {
        if (!deploy_and_start_agent(err_out)) {
            return false;
        }
        s = try_connect(1500);
    }

    if (s == INVALID_SOCKET) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "AF_HYPERV connect failed: %d", ::WSAGetLastError());
        err_out = buf;
        return false;
    }

    sock_.store(static_cast<uintptr_t>(s));
    return true;
}

std::string WslManager::send_command_locked(const std::string& cmd, bool multiline) {
    SOCKET s = static_cast<SOCKET>(sock_.load());
    if (s == INVALID_SOCKET) return {};

    int sent = ::send(s, cmd.data(), static_cast<int>(cmd.size()), 0);
    if (sent != static_cast<int>(cmd.size())) {
        disconnect_locked();
        return {};
    }

    std::string resp;
    char buf[8192];
    for (;;) {
        int n = ::recv(s, buf, sizeof(buf), 0);
        if (n <= 0) {
            disconnect_locked();
            return {};
        }
        resp.append(buf, static_cast<size_t>(n));
        if (multiline) {
            if ((resp.size() == 4 && resp == "END\n") ||
                resp.find("\nEND\n") != std::string::npos) {
                break;
            }
        } else {
            if (resp.find('\n') != std::string::npos) {
                break;
            }
        }
    }
    return resp;
}

WslSnapshot WslManager::collect_snapshot(uint64_t host_vmmem_bytes,
                                         const std::vector<WslDistroInfo>& known_distros) {
    WslSnapshot snap;
    snap.vmmem_working_set_bytes = host_vmmem_bytes;
    snap.distros = known_distros;

    if (!win::is_process_elevated()) {
        snap.requires_elevation = true;
        snap.error_message = "Administrator elevation required for AF_HYPERV";
        return snap;
    }

    std::lock_guard<std::mutex> lk(mu_);
    std::string err;
    if (!ensure_connected(err)) {
        snap.error_message = err;
        return snap;
    }

    std::string raw = send_command_locked("S\n", true);
    if (raw.empty()) {
        // Retry once in case agent exited on idle timeout
        if (!ensure_connected(err)) {
            snap.error_message = err;
            return snap;
        }
        raw = send_command_locked("S\n", true);
        if (raw.empty()) {
            snap.error_message = "AF_HYPERV read failed";
            return snap;
        }
    }

    snap.wsl2_running = true;
    snap.hvsocket_connected = true;

    std::unordered_map<uint64_t, std::string> ns_to_distro;
    uint64_t total_ticks = 0, idle_ticks = 0;

    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "END" || line.empty()) continue;

        std::vector<std::string> cols;
        size_t start = 0;
        while (start <= line.size()) {
            size_t tab = line.find('\t', start);
            if (tab == std::string::npos) {
                cols.push_back(line.substr(start));
                break;
            }
            cols.push_back(line.substr(start, tab - start));
            start = tab + 1;
        }

        if (cols.empty()) continue;
        if (cols[0] == "MEM" && cols.size() >= 9) {
            const uint64_t total_kb = std::strtoull(cols[1].c_str(), nullptr, 10);
            const uint64_t avail_kb = std::strtoull(cols[2].c_str(), nullptr, 10);
            const uint64_t buffers_kb = std::strtoull(cols[4].c_str(), nullptr, 10);
            const uint64_t cached_kb = std::strtoull(cols[5].c_str(), nullptr, 10);
            const uint64_t sreclaim_kb = std::strtoull(cols[6].c_str(), nullptr, 10);
            const uint64_t swap_total_kb = std::strtoull(cols[7].c_str(), nullptr, 10);
            const uint64_t swap_free_kb = std::strtoull(cols[8].c_str(), nullptr, 10);

            snap.mem_total_bytes = total_kb * 1024ULL;
            snap.mem_available_bytes = avail_kb * 1024ULL;
            snap.mem_used_bytes = (total_kb > avail_kb ? (total_kb - avail_kb) : 0ULL) * 1024ULL;
            snap.mem_cache_bytes = (buffers_kb + cached_kb + sreclaim_kb) * 1024ULL;
            snap.swap_total_bytes = swap_total_kb * 1024ULL;
            snap.swap_used_bytes = (swap_total_kb > swap_free_kb ? (swap_total_kb - swap_free_kb) : 0ULL) * 1024ULL;
        } else if (cols[0] == "CPU" && cols.size() >= 5) {
            total_ticks = std::strtoull(cols[1].c_str(), nullptr, 10);
            idle_ticks = std::strtoull(cols[2].c_str(), nullptr, 10);
            snap.ncpu = static_cast<uint32_t>(std::strtoul(cols[4].c_str(), nullptr, 10));
        } else if (cols[0] == "NS" && cols.size() >= 3) {
            const uint64_t ns_id = std::strtoull(cols[1].c_str(), nullptr, 10);
            const std::string matched = match_distro_prefix(cols[2], known_distros);
            if (ns_id != 0 && !matched.empty()) {
                ns_to_distro[ns_id] = matched;
            }
        } else if (cols[0] == "P" && cols.size() >= 14) {
            WslProcessInfo p;
            p.pid = static_cast<uint32_t>(std::strtoul(cols[1].c_str(), nullptr, 10));
            p.ppid = static_cast<uint32_t>(std::strtoul(cols[2].c_str(), nullptr, 10));
            p.pgid = static_cast<int32_t>(std::strtol(cols[3].c_str(), nullptr, 10));
            p.uid = static_cast<uint32_t>(std::strtoul(cols[4].c_str(), nullptr, 10));
            p.state = cols[5].empty() ? 'S' : cols[5][0];
            p.threads = static_cast<uint32_t>(std::strtoul(cols[6].c_str(), nullptr, 10));
            p.cpu_ticks = std::strtoull(cols[7].c_str(), nullptr, 10);
            p.rss_bytes = std::strtoull(cols[8].c_str(), nullptr, 10) * 1024ULL;
            p.vsize_bytes = std::strtoull(cols[9].c_str(), nullptr, 10) * 1024ULL;
            p.io_read_bytes = std::strtoull(cols[10].c_str(), nullptr, 10);
            p.io_write_bytes = std::strtoull(cols[11].c_str(), nullptr, 10);
            p.mnt_ns = std::strtoull(cols[12].c_str(), nullptr, 10);
            p.comm = cols[13];
            p.username = (cols.size() >= 15 && !cols[14].empty()) ? cols[14] : std::to_string(p.uid);
            p.cmdline = (cols.size() >= 16 && !cols[15].empty()) ? cols[15] : p.comm;
            snap.processes.push_back(std::move(p));
        }
    }

    // Compute CPU deltas
    uint64_t delta_total_ticks = 0;
    if (prev_total_cpu_ticks_ > 0 && total_ticks > prev_total_cpu_ticks_) {
        delta_total_ticks = total_ticks - prev_total_cpu_ticks_;
        const uint64_t delta_idle = (idle_ticks >= prev_idle_cpu_ticks_) ? (idle_ticks - prev_idle_cpu_ticks_) : 0;
        if (delta_total_ticks > 0) {
            const uint64_t busy = (delta_total_ticks > delta_idle) ? (delta_total_ticks - delta_idle) : 0;
            snap.cpu_percent = std::clamp(100.0 * static_cast<double>(busy) / static_cast<double>(delta_total_ticks),
                                          0.0, 100.0);
        }
    }
    prev_total_cpu_ticks_ = total_ticks;
    prev_idle_cpu_ticks_ = idle_ticks;

    const auto now_tp = std::chrono::steady_clock::now();
    double dt_sec = 0.0;
    if (prev_snap_time_.time_since_epoch().count() != 0) {
        dt_sec = std::chrono::duration<double>(now_tp - prev_snap_time_).count();
    }
    prev_snap_time_ = now_tp;

    std::unordered_map<uint32_t, uint64_t> next_proc_ticks;
    std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> next_proc_io;
    next_proc_ticks.reserve(snap.processes.size());
    next_proc_io.reserve(snap.processes.size());

    // Build PID -> index for ancestor distro resolution
    std::unordered_map<uint32_t, size_t> pid_idx;
    pid_idx.reserve(snap.processes.size());
    for (size_t i = 0; i < snap.processes.size(); ++i) {
        pid_idx[snap.processes[i].pid] = i;
        next_proc_ticks[snap.processes[i].pid] = snap.processes[i].cpu_ticks;
        next_proc_io[snap.processes[i].pid] = {snap.processes[i].io_read_bytes, snap.processes[i].io_write_bytes};

        if (delta_total_ticks > 0) {
            auto it = prev_proc_ticks_.find(snap.processes[i].pid);
            if (it != prev_proc_ticks_.end() && snap.processes[i].cpu_ticks >= it->second) {
                const uint64_t dp = snap.processes[i].cpu_ticks - it->second;
                snap.processes[i].cpu_percent = std::clamp(
                    100.0 * static_cast<double>(dp) / static_cast<double>(delta_total_ticks),
                    0.0, 100.0);
            }
        }
        if (dt_sec > 0.05) {
            auto it_io = prev_proc_io_.find(snap.processes[i].pid);
            if (it_io != prev_proc_io_.end()) {
                const uint64_t dr = (snap.processes[i].io_read_bytes >= it_io->second.first)
                                        ? (snap.processes[i].io_read_bytes - it_io->second.first) : 0;
                const uint64_t dw = (snap.processes[i].io_write_bytes >= it_io->second.second)
                                        ? (snap.processes[i].io_write_bytes - it_io->second.second) : 0;
                snap.processes[i].io_read_bps = static_cast<double>(dr) / dt_sec;
                snap.processes[i].io_write_bps = static_cast<double>(dw) / dt_sec;
            }
        }
    }
    prev_proc_ticks_ = std::move(next_proc_ticks);
    prev_proc_io_ = std::move(next_proc_io);

    // Resolve distro via mnt_ns or parent chain (handles systemd-udevd/resolved private mount namespaces)
    for (size_t i = 0; i < snap.processes.size(); ++i) {
        auto& p = snap.processes[i];
        auto it_ns = ns_to_distro.find(p.mnt_ns);
        if (it_ns != ns_to_distro.end()) {
            p.distro = it_ns->second;
            continue;
        }
        uint32_t cur = p.ppid;
        for (int depth = 0; depth < 12 && cur > 0; ++depth) {
            auto itp = pid_idx.find(cur);
            if (itp == pid_idx.end()) break;
            const auto& parent = snap.processes[itp->second];
            auto it_pns = ns_to_distro.find(parent.mnt_ns);
            if (it_pns != ns_to_distro.end()) {
                p.distro = it_pns->second;
                break;
            }
            cur = parent.ppid;
        }
        if (p.distro.empty()) {
            p.distro = "WSL2 System";
        }
    }

    return snap;
}

void WslManager::prewarm() {
    if (!win::is_process_elevated()) return;
    std::lock_guard<std::mutex> lk(mu_);
    std::string err;
    (void)ensure_connected(err);
}

Status WslManager::send_signal(uint32_t pid, int sig, bool tree) {
    if (!win::is_process_elevated()) {
        return Status::error(ErrorCode::AccessDenied, 0, "Administrator elevation required");
    }
    if (pid <= 1) {
        return Status::error(ErrorCode::InvalidArgument, 0, "Refusing to signal PID 1");
    }

    std::lock_guard<std::mutex> lk(mu_);
    std::string err;
    if (!ensure_connected(err)) {
        return Status::error(ErrorCode::SystemError, 0, err);
    }

    char cmd[64];
    std::snprintf(cmd, sizeof(cmd), "%c %u %d\n", tree ? 'T' : 'K', pid, sig);
    std::string resp = send_command_locked(cmd, false);
    if (resp.rfind("OK", 0) == 0) {
        return Status::success();
    }
    return Status::error(ErrorCode::SystemError, 0, resp.empty() ? "AF_HYPERV signal failed" : trim_ascii(resp));
}

Status WslManager::drop_caches() {
    if (!win::is_process_elevated()) {
        return Status::error(ErrorCode::AccessDenied, 0, "Administrator elevation required");
    }
    std::lock_guard<std::mutex> lk(mu_);
    std::string err;
    if (!ensure_connected(err)) {
        return Status::error(ErrorCode::SystemError, 0, err);
    }
    std::string resp = send_command_locked("D\n", false);
    if (resp.rfind("OK", 0) == 0) {
        return Status::success();
    }
    return Status::error(ErrorCode::SystemError, 0, resp.empty() ? "AF_HYPERV drop_caches failed" : trim_ascii(resp));
}

Status WslManager::terminate_distro(const std::string& distro) {
    if (distro.empty()) return Status::error(ErrorCode::InvalidArgument, 0, "Empty distro name");
    std::string out;
    DWORD code = 1;
    std::wstring args = L"--terminate \"" + win::utf8_to_wide(distro) + L"\"";
    if (!run_wsl_command(args, nullptr, 0, &out, 8000, &code) || code != 0) {
        return Status::error(ErrorCode::SystemError, 0, out.empty() ? "wsl --terminate failed" : trim_ascii(out));
    }
    return Status::success();
}

Status WslManager::shutdown_all() {
    std::string out;
    DWORD code = 1;
    if (!run_wsl_command(L"--shutdown", nullptr, 0, &out, 10000, &code) || code != 0) {
        return Status::error(ErrorCode::SystemError, 0, out.empty() ? "wsl --shutdown failed" : trim_ascii(out));
    }
    return Status::success();
}

Status WslManager::open_distro_terminal(const std::string& distro) {
    std::wstring wdistro = win::utf8_to_wide(distro);
    std::wstring args = distro.empty() ? L"" : (L"-d \"" + wdistro + L"\"");
    HINSTANCE hi = ::ShellExecuteW(nullptr, L"open", L"wsl.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(hi) <= 32) {
        return Status::error(ErrorCode::SystemError, 0, "Failed to launch wsl.exe terminal");
    }
    return Status::success();
}

} // namespace ktm
