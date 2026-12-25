#pragma once

#include "ktm/types.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace ktm::win {

#if defined(_WIN32)
class UniqueHandle {
public:
    UniqueHandle() noexcept = default;
    explicit UniqueHandle(HANDLE h) noexcept : handle_(h) {}
    ~UniqueHandle() noexcept { reset(); }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    UniqueHandle(UniqueHandle&& other) noexcept : handle_(other.handle_) {
        other.handle_ = nullptr;
    }
    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) {
            reset();
            handle_ = other.handle_;
            other.handle_ = nullptr;
        }
        return *this;
    }

    void reset(HANDLE h = nullptr) noexcept {
        if (valid()) {
            ::CloseHandle(handle_);
        }
        handle_ = h;
    }

    [[nodiscard]] HANDLE get() const noexcept { return handle_; }
    [[nodiscard]] bool valid() const noexcept {
        return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
    }
    explicit operator bool() const noexcept { return valid(); }

private:
    HANDLE handle_ = nullptr;
};

class UniqueServiceHandle {
public:
    UniqueServiceHandle() noexcept = default;
    explicit UniqueServiceHandle(SC_HANDLE h) noexcept : handle_(h) {}
    ~UniqueServiceHandle() noexcept { reset(); }

    UniqueServiceHandle(const UniqueServiceHandle&) = delete;
    UniqueServiceHandle& operator=(const UniqueServiceHandle&) = delete;

    UniqueServiceHandle(UniqueServiceHandle&& other) noexcept : handle_(other.handle_) {
        other.handle_ = nullptr;
    }
    UniqueServiceHandle& operator=(UniqueServiceHandle&& other) noexcept {
        if (this != &other) {
            reset();
            handle_ = other.handle_;
            other.handle_ = nullptr;
        }
        return *this;
    }

    void reset(SC_HANDLE h = nullptr) noexcept {
        if (handle_ != nullptr) {
            ::CloseServiceHandle(handle_);
        }
        handle_ = h;
    }

    [[nodiscard]] SC_HANDLE get() const noexcept { return handle_; }
    [[nodiscard]] bool valid() const noexcept { return handle_ != nullptr; }
    explicit operator bool() const noexcept { return valid(); }

private:
    SC_HANDLE handle_ = nullptr;
};

class UniqueRegKey {
public:
    UniqueRegKey() noexcept = default;
    explicit UniqueRegKey(HKEY k) noexcept : key_(k) {}
    ~UniqueRegKey() noexcept { reset(); }

    UniqueRegKey(const UniqueRegKey&) = delete;
    UniqueRegKey& operator=(const UniqueRegKey&) = delete;

    UniqueRegKey(UniqueRegKey&& other) noexcept : key_(other.key_) {
        other.key_ = nullptr;
    }
    UniqueRegKey& operator=(UniqueRegKey&& other) noexcept {
        if (this != &other) {
            reset();
            key_ = other.key_;
            other.key_ = nullptr;
        }
        return *this;
    }

    void reset(HKEY k = nullptr) noexcept {
        if (key_ != nullptr) {
            ::RegCloseKey(key_);
        }
        key_ = k;
    }

    [[nodiscard]] HKEY get() const noexcept { return key_; }
    [[nodiscard]] HKEY* put() noexcept { reset(); return &key_; }
    [[nodiscard]] bool valid() const noexcept { return key_ != nullptr; }
    explicit operator bool() const noexcept { return valid(); }

private:
    HKEY key_ = nullptr;
};
#endif // _WIN32

std::string wide_to_utf8(const wchar_t* wstr, int len = -1);
std::string wide_to_utf8(const std::wstring& wstr);
std::wstring utf8_to_wide(const std::string& str);

std::string to_lower_ascii(std::string s);
std::string trim_ascii(std::string_view s);
int compare_strings_native(const std::string& a, const std::string& b) noexcept;
#if defined(_WIN32)
std::string format_win32_error(DWORD err);
ErrorCode map_win32_error(DWORD err) noexcept;
#endif

bool is_process_elevated() noexcept;
bool enable_debug_privilege() noexcept;
uint64_t now_monotonic_ms() noexcept;
uint64_t now_filetime_100ns() noexcept;

struct FileVersionStrings {
    std::string file_description;
    std::string company_name;
    std::string product_name;
};

FileVersionStrings query_file_version_strings(const std::wstring& path);
std::string extract_filename(const std::string& path);

#if defined(_WIN32)
bool query_reg_wstring(HKEY key, const wchar_t* value_name, std::wstring& out, bool expand_env = false);
bool read_reg_wstring(HKEY root, const wchar_t* subkey, const wchar_t* value_name,
                      std::wstring& out, bool expand_env = false);
bool query_reg_multi_sz(HKEY key, const wchar_t* value_name, std::vector<std::wstring>& out);
bool query_reg_dword(HKEY key, const wchar_t* value_name, DWORD& out) noexcept;
bool read_reg_dword(HKEY root, const wchar_t* subkey, const wchar_t* value_name, DWORD& out) noexcept;
#endif

} // namespace ktm::win
