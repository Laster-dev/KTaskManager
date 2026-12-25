#include "ktm/platform_hooks.hpp"
#include "ktm/win_utils.hpp"

#include <Windows.h>
#include <shellapi.h>
#include <algorithm>
#include <string>
#include <vector>

namespace ktm::platform {

namespace {

int CALLBACK enum_font_family_proc(const LOGFONTW* lf, const TEXTMETRICW*, DWORD, LPARAM lparam) {
    auto* names = reinterpret_cast<std::vector<std::wstring>*>(lparam);
    if (lf && lf->lfFaceName[0] != L'\0' && lf->lfFaceName[0] != L'@') {
        names->emplace_back(lf->lfFaceName);
    }
    return 1;
}

} // namespace

bool copy_text_to_clipboard(const std::string& utf8_text) {
    if (utf8_text.empty()) return false;
    const int wlen = ::MultiByteToWideChar(CP_UTF8, 0, utf8_text.c_str(), -1, nullptr, 0);
    if (wlen <= 0) return false;
    HGLOBAL hmem = ::GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(wlen) * sizeof(wchar_t));
    if (!hmem) return false;
    auto* ptr = static_cast<wchar_t*>(::GlobalLock(hmem));
    if (!ptr) {
        ::GlobalFree(hmem);
        return false;
    }
    ::MultiByteToWideChar(CP_UTF8, 0, utf8_text.c_str(), -1, ptr, wlen);
    ::GlobalUnlock(hmem);
    if (!::OpenClipboard(nullptr)) {
        ::GlobalFree(hmem);
        return false;
    }
    ::EmptyClipboard();
    if (!::SetClipboardData(CF_UNICODETEXT, hmem)) {
        ::CloseClipboard();
        ::GlobalFree(hmem);
        return false;
    }
    ::CloseClipboard();
    return true;
}

std::vector<std::string> enumerate_system_font_families() {
    std::vector<std::wstring> names;
    if (HDC hdc = ::GetDC(nullptr)) {
        LOGFONTW lf{};
        lf.lfCharSet = DEFAULT_CHARSET;
        ::EnumFontFamiliesExW(hdc, &lf, enum_font_family_proc,
                              reinterpret_cast<LPARAM>(&names), 0);
        ::ReleaseDC(nullptr, hdc);
    }
    std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) {
        return ::_wcsicmp(a.c_str(), b.c_str()) < 0;
    });
    names.erase(std::unique(names.begin(), names.end(),
                            [](const std::wstring& a, const std::wstring& b) {
                                return ::_wcsicmp(a.c_str(), b.c_str()) == 0;
                            }),
                names.end());

    std::vector<std::string> result;
    result.reserve(names.size());
    for (const auto& name : names) {
        result.push_back(ktm::win::wide_to_utf8(name));
    }
    return result;
}

bool system_prefers_dark_theme() noexcept {
    DWORD val = 0;
    DWORD sz = sizeof(val);
    if (::RegGetValueW(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                       L"AppsUseLightTheme",
                       RRF_RT_REG_DWORD,
                       nullptr,
                       &val,
                       &sz) == ERROR_SUCCESS) {
        return val == 0;
    }
    return true;
}

bool is_ctrl_key_held() noexcept {
    return (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
}

void open_system_uri(const std::string& uri) {
    if (uri.empty()) return;
    const std::wstring wuri = ktm::win::utf8_to_wide(uri);
    ::ShellExecuteW(nullptr, L"open", wuri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void trim_current_process_memory() noexcept {
    ::HeapCompact(::GetProcessHeap(), 0);
    ::SetProcessWorkingSetSizeEx(
        ::GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1), 0);
}

std::string current_executable_path() {
    wchar_t buf[1024]{};
    const DWORD len = ::GetModuleFileNameW(nullptr, buf, 1024);
    if (len == 0 || len >= 1024) {
        return "KTaskManager.exe";
    }
    return ktm::win::wide_to_utf8(buf, static_cast<int>(len));
}

std::string default_service_icon_path() {
    wchar_t sys_dir[MAX_PATH]{};
    const UINT len = ::GetSystemDirectoryW(sys_dir, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        std::wstring full(sys_dir, len);
        if (!full.empty() && full.back() != L'\\') full += L'\\';
        full += L"filemgmt.dll";
        std::string u8 = ktm::win::wide_to_utf8(full);
        if (!u8.empty()) return u8;
    }
    return "C:\\Windows\\System32\\filemgmt.dll";
}

std::string native_task_manager_icon_path() {
    wchar_t sys_dir[MAX_PATH]{};
    const UINT len = ::GetSystemDirectoryW(sys_dir, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return ktm::win::wide_to_utf8(sys_dir, static_cast<int>(len)) + "\\Taskmgr.exe";
    }
    return "C:\\Windows\\System32\\Taskmgr.exe";
}

bool relaunch_current_executable() {
    wchar_t exe_path[1024]{};
    const DWORD len = ::GetModuleFileNameW(nullptr, exe_path, 1024);
    if (len == 0 || len >= 1024) return false;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = std::wstring(L"\"") + exe_path + L"\"";
    if (::CreateProcessW(exe_path, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
        return true;
    }
    return false;
}

} // namespace ktm::platform
