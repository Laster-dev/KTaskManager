#include "ktm/startup_collector.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <Windows.h>
#include <ShlObj.h>

namespace ktm {

namespace {

std::wstring extract_exe_from_command(const std::wstring& cmd) {
    if (cmd.empty()) {
        return {};
    }
    std::size_t start = 0;
    while (start < cmd.size() && cmd[start] == L' ') {
        ++start;
    }
    if (start >= cmd.size()) {
        return {};
    }
    if (cmd[start] == L'"') {
        auto end = cmd.find(L'"', start + 1);
        if (end != std::wstring::npos) {
            return cmd.substr(start + 1, end - start - 1);
        }
    }
    auto end = cmd.find(L' ', start);
    if (end == std::wstring::npos) {
        return cmd.substr(start);
    }
    return cmd.substr(start, end - start);
}

bool query_startup_approved(HKEY root, const wchar_t* approved_subkey, const std::wstring& value_name) {
    win::UniqueRegKey key;
    if (::RegOpenKeyExW(root, approved_subkey, 0, KEY_READ, key.put()) != ERROR_SUCCESS) {
        return true; // Default enabled if no StartupApproved override
    }
    uint8_t data[32]{};
    DWORD size = sizeof(data);
    DWORD type = 0;
    if (::RegQueryValueExW(key.get(), value_name.c_str(), nullptr, &type, data, &size) != ERROR_SUCCESS ||
        type != REG_BINARY || size < 1) {
        return true;
    }
    // Windows Task Manager convention: byte 0 even (0x02 / 0x06) = Enabled, odd (0x03 / 0x07) = Disabled
    return (data[0] & 0x01) == 0;
}

void scan_run_key(
    HKEY root,
    const wchar_t* run_subkey,
    const wchar_t* approved_subkey,
    StartupSource source,
    const char* id_prefix,
    std::vector<StartupAppInfo>& out) {
    win::UniqueRegKey key;
    if (::RegOpenKeyExW(root, run_subkey, 0, KEY_READ, key.put()) != ERROR_SUCCESS) {
        return;
    }

    DWORD idx = 0;
    wchar_t val_name[256]{};
    uint8_t val_data[2048]{};
    while (true) {
        DWORD name_len = 256;
        DWORD data_len = sizeof(val_data);
        DWORD type = 0;
        LONG rc = ::RegEnumValueW(key.get(), idx++, val_name, &name_len, nullptr, &type, val_data, &data_len);
        if (rc != ERROR_SUCCESS) {
            break;
        }
        if (type != REG_SZ && type != REG_EXPAND_SZ) {
            continue;
        }
        std::wstring wname(val_name, name_len);
        std::wstring wcmd(reinterpret_cast<const wchar_t*>(val_data));
        std::wstring wexe = extract_exe_from_command(wcmd);

        StartupAppInfo item;
        item.registry_value_name = win::wide_to_utf8(wname);
        item.id = std::string(id_prefix) + ":" + item.registry_value_name;
        item.command = win::wide_to_utf8(wcmd);
        item.target_path = win::wide_to_utf8(wexe);
        item.source = source;
        item.enabled = query_startup_approved(root, approved_subkey, wname);

        if (!wexe.empty()) {
            auto ver = win::query_file_version_strings(wexe);
            item.name = !ver.file_description.empty() ? ver.file_description : item.registry_value_name;
            item.publisher = ver.company_name;
        } else {
            item.name = item.registry_value_name;
        }

        out.push_back(std::move(item));
    }
}

void scan_startup_folder(
    REFKNOWNFOLDERID folder_id,
    HKEY approved_root,
    StartupSource source,
    const char* id_prefix,
    std::vector<StartupAppInfo>& out) {
    PWSTR folder_path = nullptr;
    if (FAILED(::SHGetKnownFolderPath(folder_id, 0, nullptr, &folder_path)) || !folder_path) {
        return;
    }
    std::wstring dir(folder_path);
    ::CoTaskMemFree(folder_path);

    std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE hfind = ::FindFirstFileW(pattern.c_str(), &fd);
    if (hfind == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }
        std::wstring fname(fd.cFileName);
        if (fname == L"desktop.ini" || fname == L"Desktop.ini") {
            continue;
        }
        std::wstring full_path = dir + L"\\" + fname;
        StartupAppInfo item;
        item.registry_value_name = win::wide_to_utf8(fname);
        item.id = std::string(id_prefix) + ":" + item.registry_value_name;
        item.name = item.registry_value_name;
        item.command = win::wide_to_utf8(full_path);
        item.target_path = item.command;
        item.source = source;
        item.enabled = query_startup_approved(
            approved_root,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder",
            fname);
        out.push_back(std::move(item));
    } while (::FindNextFileW(hfind, &fd));
    ::FindClose(hfind);
}

void scan_packaged_startup_tasks(std::vector<StartupAppInfo>& out) {
    // HKCU\Software\Classes\Local Settings\Software\Microsoft\Windows\CurrentVersion\AppModel\SystemAppData\<PFN>\<TaskId>\State
    win::UniqueRegKey root;
    const wchar_t* kPath =
        L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\SystemAppData";
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, kPath, 0, KEY_READ, root.put()) != ERROR_SUCCESS) {
        return;
    }

    DWORD pkg_idx = 0;
    wchar_t pkg_name[256]{};
    DWORD pkg_len = 256;
    while (::RegEnumKeyExW(root.get(), pkg_idx++, pkg_name, &pkg_len, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
        std::wstring wpfn(pkg_name, pkg_len);
        pkg_len = 256;

        win::UniqueRegKey pkg_key;
        if (::RegOpenKeyExW(root.get(), wpfn.c_str(), 0, KEY_READ, pkg_key.put()) != ERROR_SUCCESS) {
            continue;
        }

        DWORD task_idx = 0;
        wchar_t task_name[256]{};
        DWORD task_len = 256;
        while (::RegEnumKeyExW(pkg_key.get(), task_idx++, task_name, &task_len, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
            std::wstring wtask(task_name, task_len);
            task_len = 256;

            win::UniqueRegKey task_key;
            if (::RegOpenKeyExW(pkg_key.get(), wtask.c_str(), 0, KEY_READ, task_key.put()) != ERROR_SUCCESS) {
                continue;
            }
            DWORD state = 0;
            DWORD state_size = sizeof(state);
            DWORD type = 0;
            if (::RegQueryValueExW(task_key.get(), L"State", nullptr, &type,
                                   reinterpret_cast<LPBYTE>(&state), &state_size) == ERROR_SUCCESS &&
                type == REG_DWORD) {
                // State: 0=Disabled, 1=DisabledByUser, 2=Enabled, 3=DisabledByPolicy, 4=EnabledByPolicy
                StartupAppInfo item;
                std::string pfn = win::wide_to_utf8(wpfn);
                std::string tid = win::wide_to_utf8(wtask);
                item.registry_value_name = pfn + "\\" + tid;
                item.id = "UWP:" + item.registry_value_name;
                auto underscore = pfn.find('_');
                item.name = (underscore != std::string::npos) ? pfn.substr(0, underscore) : pfn;
                item.publisher = "Microsoft Store App";
                item.source = StartupSource::PackagedApp;
                item.enabled = (state == 2 || state == 4);
                out.push_back(std::move(item));
            }
        }
    }
}

} // namespace

void StartupCollector::collect(std::vector<StartupAppInfo>& out_items) {
    out_items.clear();

    scan_run_key(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run",
        StartupSource::RegistryCurrentUser,
        "HKCU_RUN",
        out_items);

    scan_run_key(
        HKEY_LOCAL_MACHINE,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run",
        StartupSource::RegistryLocalMachine,
        "HKLM_RUN",
        out_items);

    scan_run_key(
        HKEY_LOCAL_MACHINE,
        L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run",
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run32",
        StartupSource::RegistryLocalMachineWow64,
        "HKLM_RUN32",
        out_items);

    scan_startup_folder(FOLDERID_Startup, HKEY_CURRENT_USER, StartupSource::StartupFolderCurrentUser, "DIR_CU", out_items);
    scan_startup_folder(FOLDERID_CommonStartup, HKEY_LOCAL_MACHINE, StartupSource::StartupFolderCommon, "DIR_LM", out_items);
    scan_packaged_startup_tasks(out_items);

    std::sort(out_items.begin(), out_items.end(),
              [](const StartupAppInfo& a, const StartupAppInfo& b) {
                  return win::to_lower_ascii(a.name) < win::to_lower_ascii(b.name);
              });
}

} // namespace ktm
