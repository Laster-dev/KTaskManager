#include "ktm/win_utils.hpp"

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

namespace ktm::win {

std::string wide_to_utf8(const wchar_t* wstr, int len) {
    if (!wstr || len == 0) {
        return {};
    }
    if (len < 0) {
        if (wstr[0] == L'\0') {
            return {};
        }
        len = static_cast<int>(::wcslen(wstr));
    }
    int needed = ::WideCharToMultiByte(CP_UTF8, 0, wstr, len, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, wstr, len, out.data(), needed, nullptr, nullptr);
    return out;
}

std::string wide_to_utf8(const std::wstring& wstr) {
    if (wstr.empty()) {
        return {};
    }
    return wide_to_utf8(wstr.data(), static_cast<int>(wstr.size()));
}

std::wstring utf8_to_wide(const std::string& str) {
    if (str.empty()) {
        return {};
    }
    int needed = ::MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), out.data(), needed);
    return out;
}

std::string to_lower_ascii(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return s;
}

std::string trim_ascii(std::string_view s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return std::string(s.substr(b, e - b));
}

std::string format_win32_error(DWORD err) {
    if (err == 0) {
        return {};
    }
    wchar_t* buf = nullptr;
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    DWORD len = ::FormatMessageW(flags, nullptr, err, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::string msg;
    if (len > 0 && buf) {
        while (len > 0 && (buf[len - 1] == L'\r' || buf[len - 1] == L'\n' || buf[len - 1] == L' ')) {
            --len;
        }
        msg = wide_to_utf8(buf, static_cast<int>(len));
        ::LocalFree(buf);
    }
    return msg;
}

ErrorCode map_win32_error(DWORD err) noexcept {
    switch (err) {
        case ERROR_SUCCESS:
            return ErrorCode::Ok;
        case ERROR_ACCESS_DENIED:
        case ERROR_PRIVILEGE_NOT_HELD:
            return ErrorCode::AccessDenied;
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_SERVICE_DOES_NOT_EXIST:
        case ERROR_NOT_FOUND:
            return ErrorCode::NotFound;
        case ERROR_INVALID_PARAMETER:
        case ERROR_INVALID_HANDLE:
            return ErrorCode::InvalidArgument;
        case ERROR_NOT_SUPPORTED:
            return ErrorCode::NotSupported;
        case ERROR_TIMEOUT:
        case WAIT_TIMEOUT:
            return ErrorCode::Timeout;
        case ERROR_ALREADY_EXISTS:
        case ERROR_SERVICE_ALREADY_RUNNING:
            return ErrorCode::AlreadyExists;
        default:
            return ErrorCode::SystemError;
    }
}

bool is_process_elevated() noexcept {
    HANDLE raw_token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &raw_token)) {
        return false;
    }
    UniqueHandle token(raw_token);
    TOKEN_ELEVATION elevation{};
    DWORD ret_len = 0;
    if (!::GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &ret_len)) {
        return false;
    }
    return elevation.TokenIsElevated != 0;
}

bool enable_debug_privilege() noexcept {
    HANDLE raw_token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &raw_token)) {
        return false;
    }
    UniqueHandle token(raw_token);
    LUID luid{};
    if (!::LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid)) {
        return false;
    }
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (!::AdjustTokenPrivileges(token.get(), FALSE, &tp, sizeof(tp), nullptr, nullptr)) {
        return false;
    }
    return ::GetLastError() == ERROR_SUCCESS;
}

uint64_t now_monotonic_ms() noexcept {
    return static_cast<uint64_t>(::GetTickCount64());
}

uint64_t now_filetime_100ns() noexcept {
    FILETIME ft{};
    ::GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli{};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    return uli.QuadPart;
}

FileVersionStrings query_file_version_strings(const std::wstring& path) {
    FileVersionStrings result;
    if (path.empty()) {
        return result;
    }

    // Thread-safe process-wide cache keyed by lowercase path: eliminates repeated
    // disk PE version-resource reads across ProcessCollector, StartupCollector, etc.
    struct VersionCache {
        std::shared_mutex mu;
        std::unordered_map<std::wstring, FileVersionStrings> map;
    };
    static VersionCache cache;

    std::wstring key = path;
    for (wchar_t& ch : key) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
    }
    {
        std::shared_lock<std::shared_mutex> rlock(cache.mu);
        auto it = cache.map.find(key);
        if (it != cache.map.end()) {
            return it->second;
        }
    }

    auto store_and_return = [&](FileVersionStrings&& val) -> FileVersionStrings {
        std::unique_lock<std::shared_mutex> wlock(cache.mu);
        if (cache.map.size() < 4096) {
            cache.map.emplace(std::move(key), val);
        }
        return std::move(val);
    };

    DWORD dummy = 0;
    DWORD size = ::GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (size == 0) {
        return store_and_return(std::move(result));
    }
    std::vector<uint8_t> buffer(size);
    if (!::GetFileVersionInfoW(path.c_str(), 0, size, buffer.data())) {
        return store_and_return(std::move(result));
    }

    struct LangCodePage {
        WORD language;
        WORD code_page;
    };
    LangCodePage* trans = nullptr;
    UINT trans_len = 0;
    WORD lang = 0x0409;
    WORD cp = 0x04B0;
    if (::VerQueryValueW(buffer.data(), L"\\VarFileInfo\\Translation",
                         reinterpret_cast<void**>(&trans), &trans_len) &&
        trans && trans_len >= sizeof(LangCodePage)) {
        const size_t count = trans_len / sizeof(LangCodePage);
        const LANGID ui_lang = ::GetUserDefaultUILanguage();
        size_t best_idx = 0;
        int best_score = -1;
        for (size_t i = 0; i < count; ++i) {
            int score = 0;
            if (trans[i].language == ui_lang) score = 100;
            else if (PRIMARYLANGID(trans[i].language) == PRIMARYLANGID(ui_lang)) score = 80;
            else if (trans[i].language == 0x0804) score = 60;
            else if (trans[i].language == 0x0409) score = 40;
            else if (trans[i].language == 0x0000) score = 20;
            if (trans[i].code_page == 0x04B0) score += 5; // Unicode UTF-16LE preferred
            if (score > best_score) {
                best_score = score;
                best_idx = i;
            }
        }
        lang = trans[best_idx].language;
        cp = trans[best_idx].code_page;
    }

    auto query_str = [&](const wchar_t* field) -> std::string {
        wchar_t subblock[128]{};
        ::swprintf_s(subblock, L"\\StringFileInfo\\%04x%04x\\%s", lang, cp, field);
        wchar_t* val = nullptr;
        UINT val_len = 0;
        if (::VerQueryValueW(buffer.data(), subblock, reinterpret_cast<void**>(&val), &val_len) &&
            val && val_len > 0) {
            // Trim trailing null if included
            while (val_len > 0 && val[val_len - 1] == L'\0') {
                --val_len;
            }
            return wide_to_utf8(val, static_cast<int>(val_len));
        }
        return {};
    };

    result.file_description = query_str(L"FileDescription");
    result.company_name = query_str(L"CompanyName");
    result.product_name = query_str(L"ProductName");
    return store_and_return(std::move(result));
}

std::string extract_filename(const std::string& path) {
    auto pos = path.find_last_of("\\/");
    if (pos == std::string::npos) {
        return path;
    }
    return path.substr(pos + 1);
}

int compare_strings_native(const std::string& a, const std::string& b) noexcept {
    if (a == b) {
        return 0;
    }
    if (a.empty()) {
        return -1;
    }
    if (b.empty()) {
        return 1;
    }

    auto to_wide_fast = [](const std::string& s, wchar_t* stack_buf, int stack_cap,
                           std::wstring& heap_buf, int& out_len) -> const wchar_t* {
        int needed = ::MultiByteToWideChar(
            CP_UTF8, 0, s.data(), static_cast<int>(s.size()), stack_buf, stack_cap);
        if (needed > 0) {
            out_len = needed;
            return stack_buf;
        }
        if (::GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
            needed = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
            if (needed > 0) {
                heap_buf.resize(static_cast<size_t>(needed));
                ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), heap_buf.data(), needed);
                out_len = needed;
                return heap_buf.data();
            }
        }
        out_len = 0;
        return nullptr;
    };

    wchar_t stack_a[256];
    wchar_t stack_b[256];
    std::wstring heap_a;
    std::wstring heap_b;
    int len_a = 0;
    int len_b = 0;
    const wchar_t* wa = to_wide_fast(a, stack_a, 256, heap_a, len_a);
    const wchar_t* wb = to_wide_fast(b, stack_b, 256, heap_b, len_b);
    if (wa && wb) {
        const int res = ::CompareStringEx(
            LOCALE_NAME_USER_DEFAULT,
            LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS,
            wa, len_a,
            wb, len_b,
            nullptr, nullptr, 0);
        if (res == CSTR_LESS_THAN) return -1;
        if (res == CSTR_GREATER_THAN) return 1;
        if (res == CSTR_EQUAL) return 0;
    }

    const std::string la = to_lower_ascii(a);
    const std::string lb = to_lower_ascii(b);
    return (la < lb) ? -1 : ((la > lb) ? 1 : 0);
}

bool query_reg_wstring(HKEY key, const wchar_t* value_name, std::wstring& out, bool expand_env) {
    out.clear();
    if (!key) return false;
    wchar_t stack_buf[1024]{};
    DWORD bytes = sizeof(stack_buf) - sizeof(wchar_t);
    DWORD type = 0;
    LONG rc = ::RegQueryValueExW(key, value_name, nullptr, &type,
                                 reinterpret_cast<LPBYTE>(stack_buf), &bytes);
    if (rc == ERROR_MORE_DATA && bytes > 0 && bytes <= 1024 * 1024) {
        std::wstring heap_buf(bytes / sizeof(wchar_t) + 2, L'\0');
        DWORD hbytes = static_cast<DWORD>(heap_buf.size() * sizeof(wchar_t) - sizeof(wchar_t));
        rc = ::RegQueryValueExW(key, value_name, nullptr, &type,
                                reinterpret_cast<LPBYTE>(heap_buf.data()), &hbytes);
        if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
            return false;
        }
        const size_t wlen = hbytes / sizeof(wchar_t);
        size_t actual = 0;
        while (actual < wlen && heap_buf[actual] != L'\0') ++actual;
        heap_buf.resize(actual);
        if (expand_env && type == REG_EXPAND_SZ && !heap_buf.empty()) {
            DWORD need = ::ExpandEnvironmentStringsW(heap_buf.c_str(), nullptr, 0);
            if (need > 0 && need <= 32768) {
                std::wstring exp(need, L'\0');
                DWORD written = ::ExpandEnvironmentStringsW(heap_buf.c_str(), exp.data(), need);
                if (written > 0 && written <= need) {
                    while (!exp.empty() && exp.back() == L'\0') exp.pop_back();
                    out = std::move(exp);
                    return true;
                }
            }
        }
        out = std::move(heap_buf);
        return true;
    }
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        return false;
    }
    const size_t wlen = bytes / sizeof(wchar_t);
    size_t actual = 0;
    while (actual < wlen && stack_buf[actual] != L'\0') ++actual;
    stack_buf[actual] = L'\0';
    if (expand_env && type == REG_EXPAND_SZ && actual > 0) {
        wchar_t exp_buf[1024]{};
        DWORD need = ::ExpandEnvironmentStringsW(stack_buf, exp_buf, 1024);
        if (need > 0 && need <= 1024) {
            out.assign(exp_buf);
            return true;
        }
        if (need > 1024 && need <= 32768) {
            std::wstring exp(need, L'\0');
            DWORD written = ::ExpandEnvironmentStringsW(stack_buf, exp.data(), need);
            if (written > 0 && written <= need) {
                while (!exp.empty() && exp.back() == L'\0') exp.pop_back();
                out = std::move(exp);
                return true;
            }
        }
    }
    out.assign(stack_buf, actual);
    return true;
}

bool read_reg_wstring(HKEY root, const wchar_t* subkey, const wchar_t* value_name,
                      std::wstring& out, bool expand_env) {
    out.clear();
    UniqueRegKey key;
    if (::RegOpenKeyExW(root, subkey, 0, KEY_READ, key.put()) != ERROR_SUCCESS) {
        return false;
    }
    return query_reg_wstring(key.get(), value_name, out, expand_env);
}

bool query_reg_multi_sz(HKEY key, const wchar_t* value_name, std::vector<std::wstring>& out) {
    out.clear();
    if (!key) return false;
    DWORD bytes = 0;
    DWORD type = 0;
    if (::RegQueryValueExW(key, value_name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS ||
        type != REG_MULTI_SZ || bytes < sizeof(wchar_t) || bytes > 1024 * 1024) {
        return false;
    }
    std::vector<wchar_t> buf(bytes / sizeof(wchar_t) + 2, L'\0');
    DWORD rd = bytes;
    if (::RegQueryValueExW(key, value_name, nullptr, &type,
                           reinterpret_cast<LPBYTE>(buf.data()), &rd) != ERROR_SUCCESS ||
        type != REG_MULTI_SZ) {
        return false;
    }
    const size_t wlen = rd / sizeof(wchar_t);
    buf[wlen] = L'\0';
    buf[wlen + 1] = L'\0';
    const wchar_t* cur = buf.data();
    const wchar_t* end = buf.data() + wlen;
    while (cur < end && *cur != L'\0') {
        std::wstring item(cur);
        cur += item.size() + 1;
        out.push_back(std::move(item));
    }
    return true;
}

bool query_reg_dword(HKEY key, const wchar_t* value_name, DWORD& out) noexcept {
    if (!key) return false;
    DWORD val = 0;
    DWORD bytes = sizeof(val);
    DWORD type = 0;
    if (::RegQueryValueExW(key, value_name, nullptr, &type,
                           reinterpret_cast<LPBYTE>(&val), &bytes) != ERROR_SUCCESS ||
        type != REG_DWORD || bytes != sizeof(DWORD)) {
        return false;
    }
    out = val;
    return true;
}

bool read_reg_dword(HKEY root, const wchar_t* subkey, const wchar_t* value_name, DWORD& out) noexcept {
    UniqueRegKey key;
    if (::RegOpenKeyExW(root, subkey, 0, KEY_READ, key.put()) != ERROR_SUCCESS) {
        return false;
    }
    return query_reg_dword(key.get(), value_name, out);
}

} // namespace ktm::win
