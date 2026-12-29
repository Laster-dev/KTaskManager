#include "ktm/updater.hpp"

#include "ktm/i18n.hpp"
#include "ktm/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace ktm {

namespace {

constexpr const wchar_t* kUserAgent = L"KTaskManager-Updater/1.0";
constexpr DWORD kConnectTimeoutMs = 10000;
constexpr DWORD kSendTimeoutMs = 15000;
constexpr DWORD kRecvTimeoutMs = 20000;

struct UniqueWinHttp {
    HINTERNET h = nullptr;
    explicit UniqueWinHttp(HINTERNET handle = nullptr) noexcept : h(handle) {}
    ~UniqueWinHttp() {
        if (h) ::WinHttpCloseHandle(h);
    }
    UniqueWinHttp(const UniqueWinHttp&) = delete;
    UniqueWinHttp& operator=(const UniqueWinHttp&) = delete;
    explicit operator bool() const noexcept { return h != nullptr; }
    HINTERNET get() const noexcept { return h; }
};

using win::trim_ascii;
using win::to_lower_ascii;

bool is_hex64(const std::string& s) noexcept {
    if (s.size() != 64) return false;
    for (char c : s) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok) return false;
    }
    return true;
}

std::wstring normalize_winhttp_proxy(const std::string& raw_proxy) {
    std::string p = trim_ascii(raw_proxy);
    if (p.empty()) return {};
    // Strip scheme prefix like http:// or https:// for WinHTTP named proxy
    const size_t scheme_pos = p.find("://");
    if (scheme_pos != std::string::npos) {
        p = p.substr(scheme_pos + 3);
    }
    while (!p.empty() && p.back() == '/') {
        p.pop_back();
    }
    if (p.empty()) return {};
    return win::utf8_to_wide(p);
}

struct ParsedUrl {
    bool ok = false;
    bool is_https = true;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    std::wstring host;
    std::wstring path_and_query;
};

ParsedUrl crack_url(const std::string& utf8_url) {
    ParsedUrl out;
    const std::wstring wurl = win::utf8_to_wide(utf8_url);
    if (wurl.empty()) return out;

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!::WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
        return out;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) {
        return out;
    }
    if (!uc.lpszHostName || uc.dwHostNameLength == 0) {
        return out;
    }
    out.is_https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    out.port = uc.nPort;
    out.host.assign(uc.lpszHostName, uc.dwHostNameLength);
    if (uc.lpszUrlPath && uc.dwUrlPathLength > 0) {
        out.path_and_query.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    } else {
        out.path_and_query = L"/";
    }
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0) {
        out.path_and_query.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    out.ok = true;
    return out;
}

UniqueWinHttp open_http_session(const UpdateProxyConfig& proxy_cfg) {
    const std::wstring wproxy = normalize_winhttp_proxy(proxy_cfg.proxy_url);
    HINTERNET sess = nullptr;
    if (!wproxy.empty()) {
        sess = ::WinHttpOpen(kUserAgent,
                             WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                             wproxy.c_str(),
                             L"<local>",
                             0);
    } else {
        sess = ::WinHttpOpen(kUserAgent,
                             WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             WINHTTP_NO_PROXY_NAME,
                             WINHTTP_NO_PROXY_BYPASS,
                             0);
        if (!sess) {
            sess = ::WinHttpOpen(kUserAgent,
                                 WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                 WINHTTP_NO_PROXY_NAME,
                                 WINHTTP_NO_PROXY_BYPASS,
                                 0);
        }
    }
    if (sess) {
        ::WinHttpSetTimeouts(sess, kConnectTimeoutMs, kConnectTimeoutMs, kSendTimeoutMs, kRecvTimeoutMs);
        DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
        ::WinHttpSetOption(sess, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
    }
    return UniqueWinHttp(sess);
}

struct HttpResponse {
    bool ok = false;
    DWORD status_code = 0;
    std::string location;
    std::string body;
    std::string error;
};

HttpResponse http_get_text(const std::string& url,
                           const UpdateProxyConfig& proxy_cfg,
                           bool follow_redirects,
                           const wchar_t* accept_header,
                           size_t max_bytes,
                           const std::atomic<bool>* cancel) {
    HttpResponse resp;
    if (cancel && cancel->load(std::memory_order_relaxed)) {
        resp.error = KTMT("Operation cancelled");
        return resp;
    }

    const ParsedUrl pu = crack_url(url);
    if (!pu.ok) {
        resp.error = KTMT("Invalid update URL");
        return resp;
    }

    UniqueWinHttp sess = open_http_session(proxy_cfg);
    if (!sess) {
        resp.error = KTMT("Failed to initialize HTTP session");
        return resp;
    }

    UniqueWinHttp conn(::WinHttpConnect(sess.get(), pu.host.c_str(), pu.port, 0));
    if (!conn) {
        resp.error = KTMT("Failed to connect to update server");
        return resp;
    }

    const DWORD flags = pu.is_https ? WINHTTP_FLAG_SECURE : 0;
    UniqueWinHttp req(::WinHttpOpenRequest(conn.get(), L"GET", pu.path_and_query.c_str(),
                                           nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!req) {
        resp.error = KTMT("Failed to create HTTP request");
        return resp;
    }

    if (!follow_redirects) {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        ::WinHttpSetOption(req.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    } else {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        ::WinHttpSetOption(req.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    }

    if (accept_header && accept_header[0] != L'\0') {
        ::WinHttpAddRequestHeaders(req.get(), accept_header, static_cast<DWORD>(-1),
                                   WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    if (!::WinHttpSendRequest(req.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                              WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !::WinHttpReceiveResponse(req.get(), nullptr)) {
        const DWORD err = ::GetLastError();
        char buf[128]{};
        std::snprintf(buf, sizeof(buf), "%s (WinHTTP %lu)", KTMT("Network request failed"), static_cast<unsigned long>(err));
        resp.error = buf;
        return resp;
    }

    DWORD status = 0;
    DWORD status_sz = sizeof(status);
    ::WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz, WINHTTP_NO_HEADER_INDEX);
    resp.status_code = status;

    // Query Location header if present (useful for redirect-based latest tag discovery)
    DWORD loc_bytes = 0;
    ::WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_LOCATION,
                          WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &loc_bytes, WINHTTP_NO_HEADER_INDEX);
    if (loc_bytes > 0 && ::GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
        std::wstring wloc(loc_bytes / sizeof(wchar_t), L'\0');
        if (::WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_LOCATION,
                                  WINHTTP_HEADER_NAME_BY_INDEX, wloc.data(), &loc_bytes, WINHTTP_NO_HEADER_INDEX)) {
            while (!wloc.empty() && wloc.back() == L'\0') wloc.pop_back();
            resp.location = win::wide_to_utf8(wloc);
        }
    }

    if (max_bytes > 0 && status >= 200 && status < 300) {
        std::vector<char> chunk(16384);
        for (;;) {
            if (cancel && cancel->load(std::memory_order_relaxed)) {
                resp.error = KTMT("Operation cancelled");
                return resp;
            }
            DWORD avail = 0;
            if (!::WinHttpQueryDataAvailable(req.get(), &avail)) break;
            if (avail == 0) break;
            const DWORD to_read = static_cast<DWORD>(std::min<size_t>(avail, chunk.size()));
            DWORD read_bytes = 0;
            if (!::WinHttpReadData(req.get(), chunk.data(), to_read, &read_bytes) || read_bytes == 0) {
                break;
            }
            const size_t remaining = (resp.body.size() < max_bytes) ? (max_bytes - resp.body.size()) : 0;
            if (remaining == 0) break;
            resp.body.append(chunk.data(), std::min<size_t>(read_bytes, remaining));
        }
    }

    resp.ok = true;
    return resp;
}

bool http_download_to_file(const std::string& url,
                           const std::wstring& dest_wpath,
                           const UpdateProxyConfig& proxy_cfg,
                           uint64_t expected_size,
                           const Updater::ProgressCallback& on_progress,
                           const std::atomic<bool>* cancel,
                           std::string* out_error) {
    const ParsedUrl pu = crack_url(url);
    if (!pu.ok) {
        if (out_error) *out_error = KTMT("Invalid download URL");
        return false;
    }

    UniqueWinHttp sess = open_http_session(proxy_cfg);
    if (!sess) {
        if (out_error) *out_error = KTMT("Failed to initialize HTTP session");
        return false;
    }
    // Larger receive timeout for binary download
    ::WinHttpSetTimeouts(sess.get(), kConnectTimeoutMs, kConnectTimeoutMs, kSendTimeoutMs, 60000);

    UniqueWinHttp conn(::WinHttpConnect(sess.get(), pu.host.c_str(), pu.port, 0));
    if (!conn) {
        if (out_error) *out_error = KTMT("Failed to connect to download server");
        return false;
    }

    const DWORD flags = pu.is_https ? WINHTTP_FLAG_SECURE : 0;
    UniqueWinHttp req(::WinHttpOpenRequest(conn.get(), L"GET", pu.path_and_query.c_str(),
                                           nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!req) {
        if (out_error) *out_error = KTMT("Failed to create download request");
        return false;
    }

    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    ::WinHttpSetOption(req.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));

    if (!::WinHttpSendRequest(req.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                              WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !::WinHttpReceiveResponse(req.get(), nullptr)) {
        const DWORD err = ::GetLastError();
        if (out_error) {
            char buf[128]{};
            std::snprintf(buf, sizeof(buf), "%s (WinHTTP %lu)", KTMT("Download request failed"), static_cast<unsigned long>(err));
            *out_error = buf;
        }
        return false;
    }

    DWORD status = 0;
    DWORD status_sz = sizeof(status);
    ::WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz, WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) {
        if (out_error) {
            char buf[96]{};
            std::snprintf(buf, sizeof(buf), "HTTP %lu", static_cast<unsigned long>(status));
            *out_error = buf;
        }
        return false;
    }

    uint64_t total_bytes = expected_size;
    wchar_t cl_buf[64]{};
    DWORD cl_sz = sizeof(cl_buf);
    if (::WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_CONTENT_LENGTH,
                              WINHTTP_HEADER_NAME_BY_INDEX, cl_buf, &cl_sz, WINHTTP_NO_HEADER_INDEX)) {
        const unsigned long long parsed_cl = std::wcstoull(cl_buf, nullptr, 10);
        if (parsed_cl > 0) total_bytes = static_cast<uint64_t>(parsed_cl);
    }

    win::UniqueHandle file(::CreateFileW(dest_wpath.c_str(), GENERIC_WRITE, 0, nullptr,
                                         CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        if (out_error) *out_error = KTMT("Failed to create temporary update file");
        return false;
    }

    std::vector<char> buf(65536);
    uint64_t downloaded = 0;
    for (;;) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            file.reset();
            ::DeleteFileW(dest_wpath.c_str());
            if (out_error) *out_error = KTMT("Download cancelled");
            return false;
        }
        DWORD avail = 0;
        if (!::WinHttpQueryDataAvailable(req.get(), &avail)) {
            file.reset();
            ::DeleteFileW(dest_wpath.c_str());
            if (out_error) *out_error = KTMT("Download interrupted");
            return false;
        }
        if (avail == 0) break;

        DWORD to_read = static_cast<DWORD>(std::min<size_t>(avail, buf.size()));
        DWORD read_bytes = 0;
        if (!::WinHttpReadData(req.get(), buf.data(), to_read, &read_bytes)) {
            file.reset();
            ::DeleteFileW(dest_wpath.c_str());
            if (out_error) *out_error = KTMT("Download read error");
            return false;
        }
        if (read_bytes == 0) break;

        DWORD written = 0;
        if (!::WriteFile(file.get(), buf.data(), read_bytes, &written, nullptr) || written != read_bytes) {
            file.reset();
            ::DeleteFileW(dest_wpath.c_str());
            if (out_error) *out_error = KTMT("Failed to write update file");
            return false;
        }
        downloaded += written;
        if (on_progress) {
            on_progress(downloaded, total_bytes);
        }
    }

    if (downloaded < 65536 || (total_bytes > 0 && downloaded != total_bytes)) {
        file.reset();
        ::DeleteFileW(dest_wpath.c_str());
        if (out_error) *out_error = KTMT("Downloaded update file is incomplete or invalid");
        return false;
    }
    return true;
}

// Lightweight zero-exception JSON helpers for GitHub Release API
size_t find_json_key_value_start(const std::string& json, const char* key, size_t start_pos, size_t end_pos) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = start_pos;
    while (pos < end_pos) {
        const size_t k = json.find(needle, pos);
        if (k == std::string::npos || k >= end_pos) return std::string::npos;
        size_t i = k + needle.size();
        while (i < end_pos && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n')) ++i;
        if (i < end_pos && json[i] == ':') {
            ++i;
            while (i < end_pos && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n')) ++i;
            return i;
        }
        pos = k + needle.size();
    }
    return std::string::npos;
}

bool extract_json_string(const std::string& json, const char* key, std::string& out,
                         size_t start_pos = 0, size_t end_pos = std::string::npos) {
    if (end_pos > json.size()) end_pos = json.size();
    size_t i = find_json_key_value_start(json, key, start_pos, end_pos);
    if (i == std::string::npos || i >= end_pos || json[i] != '"') return false;
    ++i;
    std::string res;
    while (i < end_pos) {
        const char c = json[i++];
        if (c == '"') {
            out = std::move(res);
            return true;
        }
        if (c == '\\' && i < end_pos) {
            const char esc = json[i++];
            switch (esc) {
                case '"':  res.push_back('"'); break;
                case '\\': res.push_back('\\'); break;
                case '/':  res.push_back('/'); break;
                case 'n':  res.push_back('\n'); break;
                case 'r':  res.push_back('\r'); break;
                case 't':  res.push_back('\t'); break;
                case 'u':
                    if (i + 4 <= end_pos) {
                        uint32_t cp = 0;
                        bool hex_ok = true;
                        for (int k = 0; k < 4; ++k) {
                            const char hc = json[i + k];
                            cp <<= 4;
                            if (hc >= '0' && hc <= '9') cp |= static_cast<uint32_t>(hc - '0');
                            else if (hc >= 'a' && hc <= 'f') cp |= static_cast<uint32_t>(hc - 'a' + 10);
                            else if (hc >= 'A' && hc <= 'F') cp |= static_cast<uint32_t>(hc - 'A' + 10);
                            else { hex_ok = false; break; }
                        }
                        i += 4;
                        if (hex_ok && cp > 0) {
                            if (cp < 0x80u) {
                                res.push_back(static_cast<char>(cp));
                            } else if (cp < 0x800u) {
                                res.push_back(static_cast<char>(0xC0u | (cp >> 6)));
                                res.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                            } else {
                                res.push_back(static_cast<char>(0xE0u | (cp >> 12)));
                                res.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                                res.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                            }
                        }
                    }
                    break;
                default:
                    res.push_back(esc);
                    break;
            }
        } else {
            res.push_back(c);
        }
    }
    return false;
}

bool extract_json_u64(const std::string& json, const char* key, uint64_t& out,
                      size_t start_pos = 0, size_t end_pos = std::string::npos) {
    if (end_pos > json.size()) end_pos = json.size();
    size_t i = find_json_key_value_start(json, key, start_pos, end_pos);
    if (i == std::string::npos || i >= end_pos) return false;
    if (json[i] < '0' || json[i] > '9') return false;
    uint64_t v = 0;
    while (i < end_pos && json[i] >= '0' && json[i] <= '9') {
        v = v * 10 + static_cast<uint64_t>(json[i] - '0');
        ++i;
    }
    out = v;
    return true;
}

void parse_github_release_json(const std::string& json, UpdateReleaseInfo& info) {
    (void)extract_json_string(json, "tag_name", info.tag_name);
    (void)extract_json_string(json, "html_url", info.release_url);
    (void)extract_json_string(json, "body", info.release_notes);

    // Scan "assets": [ { ... }, { ... } ]
    size_t assets_start = find_json_key_value_start(json, "assets", 0, json.size());
    if (assets_start != std::string::npos && assets_start < json.size() && json[assets_start] == '[') {
        size_t pos = assets_start + 1;
        while (pos < json.size()) {
            while (pos < json.size() && json[pos] != '{' && json[pos] != ']') ++pos;
            if (pos >= json.size() || json[pos] == ']') break;
            const size_t obj_start = pos;
            int depth = 0;
            bool in_str = false;
            while (pos < json.size()) {
                const char c = json[pos++];
                if (in_str) {
                    if (c == '\\' && pos < json.size()) {
                        ++pos;
                    } else if (c == '"') {
                        in_str = false;
                    }
                } else {
                    if (c == '"') in_str = true;
                    else if (c == '{') ++depth;
                    else if (c == '}') {
                        --depth;
                        if (depth == 0) break;
                    }
                }
            }
            const size_t obj_end = pos;
            std::string name;
            std::string dl_url;
            if (extract_json_string(json, "name", name, obj_start, obj_end) &&
                extract_json_string(json, "browser_download_url", dl_url, obj_start, obj_end)) {
                const std::string lower_name = to_lower_ascii(name);
                if (lower_name == "sha256sums.txt") {
                    info.sha256_url = dl_url;
                } else if (name == Updater::kDefaultAssetName ||
                           (info.download_url.empty() && lower_name.size() > 4 &&
                            lower_name.compare(lower_name.size() - 4, 4, ".exe") == 0)) {
                    info.asset_name = name;
                    info.download_url = dl_url;
                    (void)extract_json_u64(json, "size", info.asset_size, obj_start, obj_end);
                    std::string digest;
                    if (extract_json_string(json, "digest", digest, obj_start, obj_end)) {
                        const std::string prefix = "sha256:";
                        if (digest.size() > prefix.size() &&
                            to_lower_ascii(digest.substr(0, prefix.size())) == prefix) {
                            std::string hex = to_lower_ascii(digest.substr(prefix.size()));
                            if (is_hex64(hex)) {
                                info.expected_sha256 = std::move(hex);
                            }
                        }
                    }
                }
            }
        }
    }
}

std::string extract_tag_from_release_url(const std::string& url) {
    const std::string marker = "/releases/tag/";
    const size_t p = url.find(marker);
    if (p == std::string::npos) return {};
    size_t start = p + marker.size();
    size_t end = start;
    while (end < url.size() && url[end] != '?' && url[end] != '#' && url[end] != '/' && url[end] != '"') {
        ++end;
    }
    return url.substr(start, end - start);
}

void fill_default_urls_for_tag(UpdateReleaseInfo& info) {
    if (info.tag_name.empty()) return;
    const std::string base = std::string("https://github.com/") + Updater::kRepoOwner + "/" + Updater::kRepoName;
    if (info.release_url.empty()) {
        info.release_url = base + "/releases/tag/" + info.tag_name;
    }
    if (info.asset_name.empty()) {
        info.asset_name = Updater::kDefaultAssetName;
    }
    if (info.download_url.empty()) {
        info.download_url = base + "/releases/download/" + info.tag_name + "/" + info.asset_name;
    }
    if (info.sha256_url.empty()) {
        info.sha256_url = base + "/releases/download/" + info.tag_name + "/SHA256SUMS.txt";
    }
}

std::wstring get_updates_dir_wide() {
    wchar_t* local_app = nullptr;
    std::wstring base;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app)) && local_app) {
        base = local_app;
        ::CoTaskMemFree(local_app);
    } else {
        wchar_t temp_dir[MAX_PATH]{};
        const DWORD n = ::GetTempPathW(MAX_PATH, temp_dir);
        if (n > 0 && n < MAX_PATH) base.assign(temp_dir, n);
    }
    if (!base.empty() && base.back() != L'\\' && base.back() != L'/') {
        base += L'\\';
    }
    base += L"KTaskManager\\updates";
    ::SHCreateDirectoryExW(nullptr, base.c_str(), nullptr);
    return base;
}

std::wstring get_self_exe_path_wide() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return {};
        if (len < buf.size() - 1) {
            buf.resize(len);
            return buf;
        }
        buf.resize(buf.size() * 2);
        if (buf.size() > 32768) return {};
    }
}

bool is_process_elevated() noexcept {
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elev{};
    DWORD sz = sizeof(elev);
    const BOOL ok = ::GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &sz);
    ::CloseHandle(token);
    return ok && elev.TokenIsElevated != 0;
}

} // namespace

SemVer Updater::parse_semver(const std::string& raw) {
    SemVer v;
    std::string s = trim_ascii(raw);
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) {
        s.erase(0, 1);
    }
    if (s.empty()) return v;

    // Strip build metadata (+...)
    const size_t plus = s.find('+');
    if (plus != std::string::npos) {
        s.erase(plus);
    }
    // Separate prerelease (-...)
    const size_t dash = s.find('-');
    if (dash != std::string::npos) {
        v.prerelease = s.substr(dash + 1);
        s.erase(dash);
    }

    int parts[3] = {0, 0, 0};
    int part_idx = 0;
    size_t pos = 0;
    while (pos <= s.size()) {
        if (part_idx >= 3) return v; // Reject extra dot-separated components
        const size_t dot = s.find('.', pos);
        const std::string tok = (dot == std::string::npos) ? s.substr(pos) : s.substr(pos, dot - pos);
        if (tok.empty()) return v;
        for (char c : tok) {
            if (c < '0' || c > '9') return v;
        }
        parts[part_idx++] = std::atoi(tok.c_str());
        if (dot == std::string::npos) break;
        pos = dot + 1;
    }
    if (part_idx < 2) return v;

    v.major = parts[0];
    v.minor = parts[1];
    v.patch = parts[2];
    v.valid = true;
    return v;
}

int Updater::compare_semver(const SemVer& a, const SemVer& b) noexcept {
    if (a.major != b.major) return (a.major < b.major) ? -1 : 1;
    if (a.minor != b.minor) return (a.minor < b.minor) ? -1 : 1;
    if (a.patch != b.patch) return (a.patch < b.patch) ? -1 : 1;

    const bool a_pre = !a.prerelease.empty();
    const bool b_pre = !b.prerelease.empty();
    if (!a_pre && !b_pre) return 0;
    if (a_pre && !b_pre) return -1; // prerelease < stable
    if (!a_pre && b_pre) return 1;

    // SemVer 2.0.0 dot-separated prerelease identifier comparison
    auto is_all_digits = [](std::string_view sv) noexcept -> bool {
        if (sv.empty()) return false;
        for (char ch : sv) {
            if (ch < '0' || ch > '9') return false;
        }
        return true;
    };
    size_t pa = 0, pb = 0;
    const size_t na = a.prerelease.size(), nb = b.prerelease.size();
    while (pa <= na && pb <= nb) {
        const size_t da = a.prerelease.find('.', pa);
        const size_t db = b.prerelease.find('.', pb);
        const std::string_view ia(a.prerelease.data() + pa, (da == std::string::npos) ? (na - pa) : (da - pa));
        const std::string_view ib(b.prerelease.data() + pb, (db == std::string::npos) ? (nb - pb) : (db - pb));
        if (ia != ib) {
            const bool a_num = is_all_digits(ia);
            const bool b_num = is_all_digits(ib);
            if (a_num && b_num) {
                // Compare numeric identifiers without overflow by stripping leading zeros
                auto strip_zeros = [](std::string_view sv) noexcept -> std::string_view {
                    size_t i = 0;
                    while (i + 1 < sv.size() && sv[i] == '0') ++i;
                    return sv.substr(i);
                };
                const auto sa = strip_zeros(ia);
                const auto sb = strip_zeros(ib);
                if (sa.size() != sb.size()) return (sa.size() < sb.size()) ? -1 : 1;
                const int c = sa.compare(sb);
                if (c != 0) return (c < 0) ? -1 : 1;
            } else if (a_num != b_num) {
                return a_num ? -1 : 1; // Numeric identifiers have lower precedence than non-numeric
            } else {
                const int c = ia.compare(ib);
                if (c != 0) return (c < 0) ? -1 : 1;
            }
        }
        const bool end_a = (da == std::string::npos);
        const bool end_b = (db == std::string::npos);
        if (end_a && end_b) return 0;
        if (end_a) return -1; // Fewer prerelease fields has lower precedence
        if (end_b) return 1;
        pa = da + 1;
        pb = db + 1;
    }
    return 0;
}

bool Updater::is_newer_version(const std::string& candidate, const std::string& current) {
    const SemVer cand = parse_semver(candidate);
    const SemVer curr = parse_semver(current);
    if (!cand.valid || !curr.valid) return false;
    return compare_semver(cand, curr) > 0;
}

std::string Updater::mirror_prefix_for(const UpdateProxyConfig& cfg) {
    std::string prefix;
    switch (cfg.mirror_mode) {
        case UpdateMirrorMode::Direct:
            return {};
        case UpdateMirrorMode::GhProxy:
            prefix = "https://gh-proxy.org/";
            break;
        case UpdateMirrorMode::GhFast:
            prefix = "https://ghfast.top/";
            break;
        case UpdateMirrorMode::Custom:
            prefix = trim_ascii(cfg.custom_mirror_url);
            break;
    }
    if (prefix.empty()) return {};
    if (prefix.find("://") == std::string::npos) {
        prefix = "https://" + prefix;
    }
    if (prefix.back() != '/') {
        prefix.push_back('/');
    }
    return prefix;
}

std::string Updater::apply_mirror_url(const std::string& github_url, const UpdateProxyConfig& cfg) {
    if (github_url.empty()) return {};
    const std::string prefix = mirror_prefix_for(cfg);
    if (prefix.empty()) return github_url;
    // Avoid double-prefixing
    if (github_url.size() >= prefix.size() && github_url.compare(0, prefix.size(), prefix) == 0) {
        return github_url;
    }
    return prefix + github_url;
}

std::string Updater::parse_sha256_from_sums(const std::string& sums_text, const std::string& asset_name) {
    const std::string target_lower = to_lower_ascii(asset_name);
    size_t pos = 0;
    while (pos < sums_text.size()) {
        size_t nl = sums_text.find('\n', pos);
        std::string line = (nl == std::string::npos) ? sums_text.substr(pos) : sums_text.substr(pos, nl - pos);
        line = trim_ascii(line);
        if (line.size() >= 65) {
            const std::string hash = line.substr(0, 64);
            if (is_hex64(hash)) {
                std::string rest = trim_ascii(line.substr(64));
                if (!rest.empty() && rest[0] == '*') rest.erase(0, 1);
                // Match exact filename or basename
                const size_t slash = rest.find_last_of("/\\");
                const std::string base = (slash == std::string::npos) ? rest : rest.substr(slash + 1);
                if (to_lower_ascii(base) == target_lower) {
                    return to_lower_ascii(hash);
                }
            }
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return {};
}

namespace {

void append_utf8_cp(std::string& out, uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFFu) return;
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

std::string decode_xml_entities(std::string_view src) {
    std::string out;
    out.reserve(src.size());
    size_t i = 0;
    while (i < src.size()) {
        if (src[i] == '&') {
            const size_t semi = src.find(';', i + 1);
            if (semi != std::string_view::npos && semi - i <= 12) {
                const std::string_view ent = src.substr(i + 1, semi - i - 1);
                if (ent == "lt") { out.push_back('<'); i = semi + 1; continue; }
                if (ent == "gt") { out.push_back('>'); i = semi + 1; continue; }
                if (ent == "amp") { out.push_back('&'); i = semi + 1; continue; }
                if (ent == "quot") { out.push_back('"'); i = semi + 1; continue; }
                if (ent == "apos") { out.push_back('\''); i = semi + 1; continue; }
                if (ent == "nbsp") { out.push_back(' '); i = semi + 1; continue; }
                if (!ent.empty() && ent[0] == '#') {
                    uint32_t cp = 0;
                    bool ok = false;
                    if (ent.size() > 2 && (ent[1] == 'x' || ent[1] == 'X')) {
                        ok = true;
                        for (size_t k = 2; k < ent.size(); ++k) {
                            const char c = ent[k];
                            cp <<= 4;
                            if (c >= '0' && c <= '9') cp |= static_cast<uint32_t>(c - '0');
                            else if (c >= 'a' && c <= 'f') cp |= static_cast<uint32_t>(c - 'a' + 10);
                            else if (c >= 'A' && c <= 'F') cp |= static_cast<uint32_t>(c - 'A' + 10);
                            else { ok = false; break; }
                        }
                    } else if (ent.size() > 1) {
                        ok = true;
                        for (size_t k = 1; k < ent.size(); ++k) {
                            const char c = ent[k];
                            if (c >= '0' && c <= '9') cp = cp * 10u + static_cast<uint32_t>(c - '0');
                            else { ok = false; break; }
                        }
                    }
                    if (ok && cp > 0) {
                        append_utf8_cp(out, cp);
                        i = semi + 1;
                        continue;
                    }
                }
            }
        }
        out.push_back(src[i++]);
    }
    return out;
}

std::string html_to_plain_text(std::string_view html) {
    std::string out;
    out.reserve(html.size());
    std::vector<int> list_stack; // 0 = ul, >=1 = ol next index
    size_t i = 0;
    auto push_newline = [&]() {
        if (!out.empty() && out.back() != '\n') out.push_back('\n');
    };
    while (i < html.size()) {
        if (html[i] == '<') {
            const size_t gt = html.find('>', i + 1);
            if (gt == std::string_view::npos) break;
            std::string_view raw_tag = html.substr(i + 1, gt - i - 1);
            size_t ts = 0;
            while (ts < raw_tag.size() && (raw_tag[ts] == ' ' || raw_tag[ts] == '\t' || raw_tag[ts] == '\r' || raw_tag[ts] == '\n')) ++ts;
            const bool closing = (ts < raw_tag.size() && raw_tag[ts] == '/');
            if (closing) ++ts;
            size_t te = ts;
            while (te < raw_tag.size() && raw_tag[te] != ' ' && raw_tag[te] != '\t' &&
                   raw_tag[te] != '/' && raw_tag[te] != '\r' && raw_tag[te] != '\n') ++te;
            std::string tag = to_lower_ascii(std::string(raw_tag.substr(ts, te - ts)));

            if (tag == "br") {
                out.push_back('\n');
            } else if (tag == "ol") {
                if (!closing) {
                    push_newline();
                    list_stack.push_back(1);
                } else if (!list_stack.empty()) {
                    list_stack.pop_back();
                    push_newline();
                }
            } else if (tag == "ul") {
                if (!closing) {
                    push_newline();
                    list_stack.push_back(0);
                } else if (!list_stack.empty()) {
                    list_stack.pop_back();
                    push_newline();
                }
            } else if (tag == "li") {
                if (!closing) {
                    push_newline();
                    if (!list_stack.empty() && list_stack.back() >= 1) {
                        out += std::to_string(list_stack.back()) + ". ";
                        ++list_stack.back();
                    } else {
                        out += "- ";
                    }
                } else {
                    push_newline();
                }
            } else if (closing && (tag == "p" || tag == "div" || tag == "h1" || tag == "h2" ||
                                   tag == "h3" || tag == "h4" || tag == "h5" || tag == "h6" || tag == "pre")) {
                push_newline();
                if (!out.empty() && (out.size() < 2 || out[out.size() - 2] != '\n')) {
                    out.push_back('\n');
                }
            }
            i = gt + 1;
        } else {
            const size_t next_lt = html.find('<', i);
            const std::string_view chunk = (next_lt == std::string_view::npos)
                ? html.substr(i)
                : html.substr(i, next_lt - i);
            const std::string decoded = decode_xml_entities(chunk);
            for (char c : decoded) {
                if (c == '\r') continue;
                if (c == '\n') {
                    // Preserve explicit newlines inside text only if previous char wasn't already a newline
                    if (!out.empty() && out.back() != '\n') out.push_back('\n');
                } else {
                    out.push_back(c);
                }
            }
            i = (next_lt == std::string_view::npos) ? html.size() : next_lt;
        }
    }

    // Collapse excessive blank lines and trim outer whitespace
    std::string clean;
    clean.reserve(out.size());
    int nl_run = 0;
    for (char c : out) {
        if (c == '\n') {
            if (clean.empty()) continue;
            if (++nl_run <= 2) clean.push_back('\n');
        } else {
            nl_run = 0;
            clean.push_back(c);
        }
    }
    while (!clean.empty() && (clean.back() == '\n' || clean.back() == ' ' || clean.back() == '\t')) {
        clean.pop_back();
    }
    return clean;
}

} // namespace

std::string Updater::extract_release_notes_from_atom(const std::string& atom_xml, const std::string& tag_name) {
    if (atom_xml.empty() || tag_name.empty()) return {};
    const std::string tag_needle = "/releases/tag/" + tag_name;
    const std::string id_needle = "/" + tag_name + "</id>";
    const std::string title_needle = "<title>" + tag_name + "</title>";

    size_t pos = 0;
    while (pos < atom_xml.size()) {
        const size_t entry_start = atom_xml.find("<entry>", pos);
        if (entry_start == std::string::npos) break;
        const size_t entry_end = atom_xml.find("</entry>", entry_start);
        if (entry_end == std::string::npos) break;
        const std::string_view entry(atom_xml.data() + entry_start, entry_end - entry_start);

        // Ignore references inside release notes. An explicit release link
        // takes precedence over a human-readable title or alternate entry ID.
        const size_t c_open = entry.find("<content");
        if (c_open == std::string_view::npos) {
            pos = entry_end + 8;
            continue;
        }
        const size_t c_gt = entry.find('>', c_open);
        const size_t c_close = entry.find("</content>", c_open);
        if (c_gt == std::string_view::npos || c_close == std::string_view::npos || c_close <= c_gt) {
            pos = entry_end + 8;
            continue;
        }
        std::string metadata(entry.substr(0, c_open));
        metadata.append(entry.substr(c_close + std::string_view("</content>").size()));
        bool has_release_link = false;
        bool matched = false;
        for (size_t link = metadata.find("<link"); link != std::string_view::npos;) {
            const auto end = metadata.find('>', link);
            if (end == std::string_view::npos) break;
            auto attrs = std::string_view(metadata).substr(link + 5, end - link - 5);
            link = metadata.find("<link", end + 1);
            constexpr std::string_view space = " \t\r\n";
            if (attrs.empty() || space.find(attrs.front()) == std::string_view::npos) continue;
            std::string_view url;
            while (!attrs.empty()) {
                const auto start = attrs.find_first_not_of(space);
                if (start == std::string_view::npos) break;
                const auto sep = attrs.find_first_of("= \t\r\n", start);
                if (sep == std::string_view::npos) break;
                const auto eq = attrs.find_first_not_of(space, sep);
                if (eq == std::string_view::npos || attrs[eq] != '=') break;
                const auto quote = attrs.find_first_not_of(space, eq + 1);
                if (quote == std::string_view::npos || (attrs[quote] != '"' && attrs[quote] != '\'')) break;
                const auto close = attrs.find(attrs[quote], quote + 1);
                if (close == std::string_view::npos) break;
                if (attrs.substr(start, sep - start) == "href") {
                    url = attrs.substr(quote + 1, close - quote - 1);
                    break;
                }
                attrs.remove_prefix(close + 1);
            }
            url = url.substr(0, url.find_first_of("?#"));
            if (url.ends_with('/')) url.remove_suffix(1);
            if (url.find("/releases/tag/") == std::string_view::npos) continue;
            has_release_link = true;
            if (url.ends_with(tag_needle)) {
                matched = true;
                break;
            }
        }
        if (!has_release_link) {
            matched = metadata.find(id_needle) != std::string_view::npos ||
                      metadata.find(title_needle) != std::string_view::npos;
        }
        if (matched) {
            const auto raw_content = entry.substr(c_gt + 1, c_close - c_gt - 1);
            return html_to_plain_text(decode_xml_entities(raw_content));
        }
        pos = entry_end + 8;
    }
    return {};
}

UpdateCheckResult Updater::check_for_updates(const UpdateProxyConfig& proxy_cfg,
                                             const std::atomic<bool>* cancel) {
    UpdateCheckResult result;
    result.current_version = current_version();

    const std::string api_url = std::string("https://api.github.com/repos/") +
                                kRepoOwner + "/" + kRepoName + "/releases/latest";
    const std::string latest_web_url = std::string("https://github.com/") +
                                       kRepoOwner + "/" + kRepoName + "/releases/latest";
    const std::string atom_feed_url = std::string("https://github.com/") +
                                      kRepoOwner + "/" + kRepoName + "/releases.atom";
    const bool use_mirror = (proxy_cfg.mirror_mode != UpdateMirrorMode::Direct) &&
                            !mirror_prefix_for(proxy_cfg).empty();

    auto try_web_redirect = [&](bool via_mirror, const UpdateProxyConfig& cfg_override) -> bool {
        const std::string req_url = via_mirror ? apply_mirror_url(latest_web_url, cfg_override) : latest_web_url;
        HttpResponse r = http_get_text(req_url, cfg_override, false, nullptr, 0, cancel);
        if (!r.ok) {
            result.error_message = r.error;
            return false;
        }
        if ((r.status_code == 301 || r.status_code == 302 || r.status_code == 307 || r.status_code == 308) &&
            !r.location.empty()) {
            const std::string tag = extract_tag_from_release_url(r.location);
            if (!tag.empty()) {
                result.release.tag_name = tag;
                fill_default_urls_for_tag(result.release);
                result.used_mirror = via_mirror;
                return true;
            }
        }
        return false;
    };

    bool github_api_tried = false;
    auto try_github_api = [&]() -> bool {
        github_api_tried = true;
        HttpResponse r = http_get_text(
            api_url,
            proxy_cfg,
            true,
            L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28",
            512 * 1024,
            cancel);
        if (!r.ok) {
            result.error_message = r.error;
            return false;
        }
        if (r.status_code < 200 || r.status_code >= 300) {
            char buf[96]{};
            std::snprintf(buf, sizeof(buf), "GitHub API HTTP %lu", static_cast<unsigned long>(r.status_code));
            result.error_message = buf;
            return false;
        }
        parse_github_release_json(r.body, result.release);
        if (result.release.tag_name.empty()) {
            result.error_message = KTMT("Failed to parse latest release information");
            return false;
        }
        fill_default_urls_for_tag(result.release);
        result.used_mirror = false;
        return true;
    };

    auto try_atom_release_notes = [&](bool via_mirror) -> bool {
        if (result.release.tag_name.empty()) return false;
        const std::string req_url = via_mirror ? apply_mirror_url(atom_feed_url, proxy_cfg) : atom_feed_url;
        HttpResponse r = http_get_text(
            req_url,
            proxy_cfg,
            true,
            L"Accept: application/atom+xml, application/xml, text/xml",
            512 * 1024,
            cancel);
        if (!r.ok || r.status_code < 200 || r.status_code >= 300 || r.body.empty()) {
            return false;
        }
        std::string notes = extract_release_notes_from_atom(r.body, result.release.tag_name);
        if (notes.empty()) return false;
        result.release.release_notes = std::move(notes);
        return true;
    };

    bool fetched = false;
    if (use_mirror) {
        // When mirror acceleration is configured, check via mirror redirect first (fast & reliable in CN),
        // then fall back to GitHub API / direct redirect.
        fetched = try_web_redirect(true, proxy_cfg);
        if (!fetched) {
            fetched = try_github_api();
        }
        if (!fetched) {
            fetched = try_web_redirect(false, proxy_cfg);
        }
    } else {
        fetched = try_github_api();
        if (!fetched) {
            fetched = try_web_redirect(false, proxy_cfg);
        }
    }
    if (!fetched && !(cancel && cancel->load(std::memory_order_relaxed))) {
        // Auto-fallback to built-in mirrors if configured source & direct GitHub both fail
        for (UpdateMirrorMode m : {UpdateMirrorMode::GhProxy, UpdateMirrorMode::GhFast}) {
            if (use_mirror && proxy_cfg.mirror_mode == m) continue;
            UpdateProxyConfig mcfg = proxy_cfg;
            mcfg.mirror_mode = m;
            if (try_web_redirect(true, mcfg)) {
                fetched = true;
                break;
            }
        }
    }

    if (!fetched) {
        if (result.error_message.empty()) {
            result.error_message = KTMT("Unable to check for updates; please check network or proxy settings");
        }
        return result;
    }

    const SemVer parsed = parse_semver(result.release.tag_name);
    if (parsed.valid) {
        char vbuf[64]{};
        std::snprintf(vbuf, sizeof(vbuf), "%d.%d.%d", parsed.major, parsed.minor, parsed.patch);
        result.release.version = vbuf;
        if (!parsed.prerelease.empty()) {
            result.release.version += "-";
            result.release.version += parsed.prerelease;
        }
    } else {
        result.release.version = result.release.tag_name;
    }

    result.ok = true;
    result.error_message.clear();
    result.has_update = is_newer_version(result.release.tag_name, result.current_version);
    if (result.release.release_notes.empty()) {
        // Best-effort enrichment of release notes / asset size / SHA-256 (even when already up to date,
        // so the user can view historical release notes for the current/latest version).
        const bool was_mirror = result.used_mirror;
        if (!github_api_tried) {
            UpdateReleaseInfo saved = result.release;
            result.release = UpdateReleaseInfo{};
            if (try_github_api()) {
                const SemVer enriched_ver = parse_semver(result.release.tag_name);
                if (enriched_ver.valid) {
                    char eb[64]{};
                    std::snprintf(eb, sizeof(eb), "%d.%d.%d", enriched_ver.major, enriched_ver.minor, enriched_ver.patch);
                    result.release.version = eb;
                    if (!enriched_ver.prerelease.empty()) {
                        result.release.version += "-";
                        result.release.version += enriched_ver.prerelease;
                    }
                } else {
                    result.release.version = result.release.tag_name;
                }
                result.has_update = is_newer_version(result.release.tag_name, result.current_version);
            } else {
                result.release = std::move(saved);
                result.error_message.clear();
            }
        }
        // When GitHub API is rate-limited (HTTP 403 on shared proxy/VPN IPs), fall back to releases.atom
        if (result.release.release_notes.empty()) {
            bool got_notes = false;
            if (use_mirror) {
                got_notes = try_atom_release_notes(true);
            }
            if (!got_notes) {
                got_notes = try_atom_release_notes(false);
            }
            if (!got_notes && !use_mirror) {
                // Auto-try built-in mirrors when direct releases.atom fetch fails
                for (UpdateMirrorMode m : {UpdateMirrorMode::GhProxy, UpdateMirrorMode::GhFast}) {
                    UpdateProxyConfig mcfg = proxy_cfg;
                    mcfg.mirror_mode = m;
                    const std::string req_url = apply_mirror_url(atom_feed_url, mcfg);
                    HttpResponse r = http_get_text(
                        req_url,
                        mcfg,
                        true,
                        L"Accept: application/atom+xml, application/xml, text/xml",
                        512 * 1024,
                        cancel);
                    if (r.ok && r.status_code >= 200 && r.status_code < 300 && !r.body.empty()) {
                        std::string notes = extract_release_notes_from_atom(r.body, result.release.tag_name);
                        if (!notes.empty()) {
                            result.release.release_notes = std::move(notes);
                            break;
                        }
                    }
                }
            }
        }
        result.used_mirror = was_mirror;
    }
    return result;
}

std::string Updater::compute_file_sha256(const std::string& file_path) {
    const std::wstring wpath = win::utf8_to_wide(file_path);
    if (wpath.empty()) return {};

    win::UniqueHandle file(::CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                         nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) return {};

    BCRYPT_ALG_HANDLE alg = nullptr;
    if (::BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        return {};
    }

    DWORD obj_len = 0;
    DWORD cb_data = 0;
    if (::BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len),
                            sizeof(obj_len), &cb_data, 0) < 0 || obj_len == 0) {
        ::BCryptCloseAlgorithmProvider(alg, 0);
        return {};
    }

    std::vector<UCHAR> hash_obj(obj_len);
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (::BCryptCreateHash(alg, &hash, hash_obj.data(), obj_len, nullptr, 0, 0) < 0) {
        ::BCryptCloseAlgorithmProvider(alg, 0);
        return {};
    }

    std::vector<UCHAR> buf(65536);
    bool ok = true;
    for (;;) {
        DWORD read_bytes = 0;
        if (!::ReadFile(file.get(), buf.data(), static_cast<DWORD>(buf.size()), &read_bytes, nullptr)) {
            ok = false;
            break;
        }
        if (read_bytes == 0) break;
        if (::BCryptHashData(hash, buf.data(), read_bytes, 0) < 0) {
            ok = false;
            break;
        }
    }

    UCHAR digest[32]{};
    if (ok && ::BCryptFinishHash(hash, digest, sizeof(digest), 0) < 0) {
        ok = false;
    }

    ::BCryptDestroyHash(hash);
    ::BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return {};

    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (UCHAR b : digest) {
        hex.push_back(kHex[(b >> 4) & 0xF]);
        hex.push_back(kHex[b & 0xF]);
    }
    return hex;
}

UpdateDownloadResult Updater::download_release(const UpdateReleaseInfo& release,
                                               const UpdateProxyConfig& proxy_cfg,
                                               ProgressCallback on_progress,
                                               const std::atomic<bool>* cancel) {
    UpdateDownloadResult res;
    if (release.download_url.empty()) {
        res.error_message = KTMT("Missing update download URL");
        return res;
    }

    // 1. Resolve expected SHA-256 if not already provided by API digest
    std::string expected_sha = to_lower_ascii(release.expected_sha256);
    const bool use_mirror = (proxy_cfg.mirror_mode != UpdateMirrorMode::Direct) &&
                            !mirror_prefix_for(proxy_cfg).empty();
    // Build ordered candidate URLs with automatic mirror fallback:
    // - If a mirror is configured: configured mirror -> direct GitHub -> remaining built-in mirrors.
    // - If direct mode is configured: direct GitHub -> built-in mirrors (GhProxy, GhFast).
    auto build_fallback_candidates = [&](const std::string& github_url) -> std::vector<std::pair<std::string, bool>> {
        std::vector<std::pair<std::string, bool>> list;
        auto push_unique = [&](std::string u, bool mirrored) {
            if (u.empty()) return;
            for (const auto& item : list) {
                if (item.first == u) return;
            }
            list.emplace_back(std::move(u), mirrored);
        };
        if (use_mirror) {
            push_unique(apply_mirror_url(github_url, proxy_cfg), true);
            push_unique(github_url, false);
        } else {
            push_unique(github_url, false);
        }
        for (UpdateMirrorMode m : {UpdateMirrorMode::GhProxy, UpdateMirrorMode::GhFast}) {
            UpdateProxyConfig mcfg = proxy_cfg;
            mcfg.mirror_mode = m;
            push_unique(apply_mirror_url(github_url, mcfg), true);
        }
        return list;
    };

    if (expected_sha.empty() && !release.sha256_url.empty()) {
        for (const auto& [cand_url, is_mir] : build_fallback_candidates(release.sha256_url)) {
            if (cancel && cancel->load(std::memory_order_relaxed)) break;
            (void)is_mir;
            HttpResponse sr = http_get_text(cand_url, proxy_cfg, true, nullptr, 64 * 1024, cancel);
            if (sr.ok && sr.status_code >= 200 && sr.status_code < 300) {
                const std::string asset = release.asset_name.empty() ? kDefaultAssetName : release.asset_name;
                expected_sha = parse_sha256_from_sums(sr.body, asset);
                if (!expected_sha.empty()) break;
            }
        }
    }

    // 2. Prepare destination paths under %LOCALAPPDATA%\KTaskManager\updates
    const std::wstring updates_dir = get_updates_dir_wide();
    std::string safe_tag = release.tag_name.empty() ? "latest" : release.tag_name;
    for (char& c : safe_tag) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_')) {
            c = '_';
        }
    }
    const std::wstring final_wpath = updates_dir + L"\\KTaskManager-" + win::utf8_to_wide(safe_tag) + L".exe";
    const std::wstring part_wpath = final_wpath + L".part";

    // Reuse already-downloaded & verified binary if present
    if (!expected_sha.empty() && ::GetFileAttributesW(final_wpath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        const std::string existing_sha = compute_file_sha256(win::wide_to_utf8(final_wpath));
        if (!existing_sha.empty() && existing_sha == expected_sha) {
            res.ok = true;
            res.verified_sha256 = true;
            res.local_file_path = win::wide_to_utf8(final_wpath);
            res.actual_sha256 = existing_sha;
            return res;
        }
    }

    // 3. Download binary with automatic mirror fallback
    std::string err;
    bool dl_ok = false;
    for (const auto& [cand_url, is_mir] : build_fallback_candidates(release.download_url)) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            err = KTMT("Download cancelled");
            break;
        }
        err.clear();
        dl_ok = http_download_to_file(cand_url, part_wpath, proxy_cfg, release.asset_size, on_progress, cancel, &err);
        if (dl_ok) {
            res.used_mirror = is_mir;
            break;
        }
    }

    if (!dl_ok) {
        res.error_message = err.empty() ? KTMT("Failed to download update package") : err;
        return res;
    }

    // 4. Verify SHA-256 integrity (mandatory — refuse to install unverified binaries)
    const std::string part_utf8 = win::wide_to_utf8(part_wpath);
    res.actual_sha256 = compute_file_sha256(part_utf8);
    if (expected_sha.empty()) {
        ::DeleteFileW(part_wpath.c_str());
        res.error_message = KTMT("SHA-256 checksum unavailable; refusing to apply unverified update");
        return res;
    }
    if (res.actual_sha256.empty() || res.actual_sha256 != expected_sha) {
        ::DeleteFileW(part_wpath.c_str());
        res.error_message = KTMT("SHA-256 verification failed; update file may be corrupted");
        return res;
    }
    res.verified_sha256 = true;

    if (!::MoveFileExW(part_wpath.c_str(), final_wpath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(part_wpath.c_str());
        res.error_message = KTMT("Failed to finalize downloaded update file");
        return res;
    }

    res.ok = true;
    res.local_file_path = win::wide_to_utf8(final_wpath);
    return res;
}

bool Updater::launch_apply_update(const std::string& downloaded_exe_path, std::string* out_error) {
    const std::wstring new_exe = win::utf8_to_wide(downloaded_exe_path);
    const std::wstring cur_exe = get_self_exe_path_wide();
    if (new_exe.empty() || cur_exe.empty()) {
        if (out_error) *out_error = KTMT("Invalid executable path for update");
        return false;
    }
    if (::GetFileAttributesW(new_exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        if (out_error) *out_error = KTMT("Downloaded update file not found");
        return false;
    }

    const DWORD pid = ::GetCurrentProcessId();
    std::wstring cmd = L"\"";
    cmd += new_exe;
    cmd += L"\" --apply-update ";
    cmd += std::to_wstring(pid);
    cmd += L" \"";
    cmd += cur_exe;
    cmd += L"\"";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(new_exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                          0, nullptr, nullptr, &si, &pi)) {
        if (out_error) *out_error = KTMT("Failed to launch updater process");
        return false;
    }
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return true;
}

bool Updater::handle_update_cli(int argc, char** argv) {
    // Parse wide command line directly via CommandLineToArgvW so non-ASCII paths (e.g. Chinese
    // user profiles / install directories) are never mangled by ANSI argv -> UTF-8 conversion.
    int wargc = 0;
    LPWSTR* wargv = ::CommandLineToArgvW(::GetCommandLineW(), &wargc);
    auto free_wargv = [&]() {
        if (wargv) {
            ::LocalFree(wargv);
            wargv = nullptr;
        }
    };

    auto get_arg_w = [&](int idx) -> std::wstring {
        if (wargv && idx < wargc && wargv[idx]) {
            return std::wstring(wargv[idx]);
        }
        if (argv && idx < argc && argv[idx]) {
            return win::utf8_to_wide(argv[idx]);
        }
        return {};
    };
    const int eff_argc = wargv ? wargc : argc;
    const std::wstring arg1 = (eff_argc >= 2) ? get_arg_w(1) : std::wstring{};

    if (eff_argc >= 4 && arg1 == L"--apply-update") {
        const DWORD old_pid = static_cast<DWORD>(std::wcstoul(get_arg_w(2).c_str(), nullptr, 10));
        const std::wstring target_exe = get_arg_w(3);
        free_wargv();
        const std::wstring self_exe = get_self_exe_path_wide();
        if (target_exe.empty() || self_exe.empty()) {
            return true;
        }

        // 1. Wait for the old KTaskManager process to exit cleanly
        if (old_pid != 0) {
            HANDLE old_proc = ::OpenProcess(SYNCHRONIZE, FALSE, old_pid);
            if (old_proc) {
                ::WaitForSingleObject(old_proc, 12000);
                ::CloseHandle(old_proc);
            }
        }

        // 2. Replace target_exe with self_exe (retry briefly for AV / handle release)
        const std::wstring backup_exe = target_exe + L".old";
        bool replaced = false;
        DWORD last_err = 0;

        for (int attempt = 0; attempt < 25; ++attempt) {
            ::DeleteFileW(backup_exe.c_str());
            const bool moved_old = (::MoveFileExW(target_exe.c_str(), backup_exe.c_str(),
                                                  MOVEFILE_REPLACE_EXISTING) != FALSE);
            if (!moved_old) {
                last_err = ::GetLastError();
                if (last_err == ERROR_ACCESS_DENIED && !is_process_elevated()) {
                    // Target resides in a protected directory (e.g. Program Files): elevate helper once
                    std::wstring params = L"--apply-update 0 \"";
                    params += target_exe;
                    params += L"\"";
                    SHELLEXECUTEINFOW sei{};
                    sei.cbSize = sizeof(sei);
                    sei.lpVerb = L"runas";
                    sei.lpFile = self_exe.c_str();
                    sei.lpParameters = params.c_str();
                    sei.nShow = SW_HIDE;
                    ::ShellExecuteExW(&sei);
                    return true;
                }
                ::Sleep(200);
                continue;
            }

            if (::CopyFileW(self_exe.c_str(), target_exe.c_str(), FALSE)) {
                replaced = true;
                break;
            }
            last_err = ::GetLastError();
            // Rollback
            ::MoveFileExW(backup_exe.c_str(), target_exe.c_str(), MOVEFILE_REPLACE_EXISTING);
            ::Sleep(200);
        }

        // 3. Relaunch updated target executable and pass self_exe for cleanup
        const std::wstring launch_exe = replaced ? target_exe : self_exe;
        std::wstring cmd = L"\"";
        cmd += launch_exe;
        cmd += L"\"";
        if (replaced) {
            cmd += L" --cleanup-update \"";
            cmd += self_exe;
            cmd += L"\"";
        }
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (::CreateProcessW(launch_exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                             0, nullptr, nullptr, &si, &pi)) {
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
        }
        return true;
    }

    if (eff_argc >= 3 && arg1 == L"--cleanup-update") {
        const std::wstring temp_exe = get_arg_w(2);
        free_wargv();
        const std::wstring self_exe = get_self_exe_path_wide();
        std::thread([temp_exe, self_exe]() {
            ::Sleep(1500);
            if (!self_exe.empty()) {
                ::DeleteFileW((self_exe + L".old").c_str());
            }
            if (!temp_exe.empty()) {
                for (int i = 0; i < 10; ++i) {
                    if (::DeleteFileW(temp_exe.c_str()) || ::GetLastError() == ERROR_FILE_NOT_FOUND) {
                        break;
                    }
                    ::Sleep(300);
                }
            }
        }).detach();
        return false;
    }

    free_wargv();
    return false;
}

} // namespace ktm
