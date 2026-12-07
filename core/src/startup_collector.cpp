#include "ktm/startup_collector.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <Windows.h>
#include <ShlObj.h>
#include <shlwapi.h>

namespace ktm {

namespace {

bool file_exists_w(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD attr = ::GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring expand_env_vars(const std::wstring& in) {
    if (in.find(L'%') == std::wstring::npos) {
        return in;
    }
    DWORD needed = ::ExpandEnvironmentStringsW(in.c_str(), nullptr, 0);
    if (needed == 0 || needed > 4096) {
        return in;
    }
    std::wstring out(needed, L'\0');
    DWORD written = ::ExpandEnvironmentStringsW(in.c_str(), out.data(), needed);
    if (written == 0) {
        return in;
    }
    while (!out.empty() && out.back() == L'\0') {
        out.pop_back();
    }
    return out;
}

std::wstring extract_exe_from_command(const std::wstring& raw_cmd) {
    if (raw_cmd.empty()) {
        return {};
    }
    std::wstring cmd = expand_env_vars(raw_cmd);
    std::size_t start = 0;
    while (start < cmd.size() && (cmd[start] == L' ' || cmd[start] == L'\t')) {
        ++start;
    }
    if (start >= cmd.size()) {
        return {};
    }
    if (cmd[start] == L'"') {
        auto end = cmd.find(L'"', start + 1);
        if (end != std::wstring::npos) {
            return expand_env_vars(cmd.substr(start + 1, end - start - 1));
        }
    }

    // Unquoted command line: follow CreateProcessW search rule so paths with spaces
    // like C:\Program Files (x86)\IncrediBuild\AgentTrayIcon.exe /arg resolve cleanly.
    std::wstring rest = cmd.substr(start);
    if (file_exists_w(rest)) {
        return rest;
    }
    std::size_t pos = 0;
    while (pos < rest.size()) {
        std::size_t sp = rest.find(L' ', pos);
        std::wstring cand = (sp == std::wstring::npos) ? rest : rest.substr(0, sp);
        if (file_exists_w(cand)) {
            return cand;
        }
        if (cand.size() < 4 || cand.rfind(L".exe") != cand.size() - 4) {
            std::wstring with_exe = cand + L".exe";
            if (file_exists_w(with_exe)) {
                return with_exe;
            }
        }
        if (sp == std::wstring::npos) break;
        pos = sp + 1;
    }

    auto end = rest.find(L' ');
    return (end == std::wstring::npos) ? rest : rest.substr(0, end);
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

std::string resolve_indirect_w(const wchar_t* raw) {
    if (!raw || !raw[0]) return {};
    if (raw[0] == L'@') {
        wchar_t out[512]{};
        if (SUCCEEDED(::SHLoadIndirectString(raw, out, static_cast<UINT>(_countof(out)), nullptr)) && out[0]) {
            return win::wide_to_utf8(out);
        }
        return {};
    }
    std::string s = win::wide_to_utf8(raw);
    if (s.rfind("ms-resource:", 0) == 0) return {};
    return s;
}

std::string resolve_manifest_indirect(const std::wstring& full_name, const std::string& raw_val) {
    if (raw_val.empty()) return {};
    if (raw_val.rfind("ms-resource:", 0) == 0) {
        std::string res = raw_val.substr(12);
        while (!res.empty() && res[0] == '/') res.erase(res.begin());
        size_t us = full_name.find(L'_');
        std::wstring pkg_base = (us == std::wstring::npos) ? full_name : full_name.substr(0, us);
        std::wstring spec1 = L"@{" + full_name + L"?ms-resource://" + pkg_base + L"/" + win::utf8_to_wide(res) + L"}";
        if (auto r1 = resolve_indirect_w(spec1.c_str()); !r1.empty()) return r1;
        std::wstring spec2 = L"@{" + full_name + L"?ms-resource://" + pkg_base + L"/Resources/" + win::utf8_to_wide(res) + L"}";
        if (auto r2 = resolve_indirect_w(spec2.c_str()); !r2.empty()) return r2;
        return {};
    }
    if (raw_val[0] == '@') {
        return resolve_indirect_w(win::utf8_to_wide(raw_val).c_str());
    }
    return raw_val;
}

std::string extract_xml_tag(const std::string& xml, const char* tag) {
    std::string open_tag = std::string("<") + tag;
    size_t p = xml.find(open_tag);
    if (p == std::string::npos) return {};
    size_t gt = xml.find('>', p);
    if (gt == std::string::npos) return {};
    size_t close_p = xml.find(std::string("</") + tag + ">", gt + 1);
    if (close_p == std::string::npos || close_p <= gt + 1) return {};
    return xml.substr(gt + 1, close_p - (gt + 1));
}

std::string extract_xml_attr(const std::string& xml, const char* elem_prefix, const char* attr) {
    size_t p = xml.find(elem_prefix);
    if (p == std::string::npos) return {};
    size_t gt = xml.find('>', p);
    if (gt == std::string::npos) return {};
    std::string needle = std::string(attr) + "=\"";
    size_t ap = xml.find(needle, p);
    if (ap == std::string::npos || ap >= gt) return {};
    ap += needle.size();
    size_t eq = xml.find('"', ap);
    if (eq == std::string::npos || eq > gt) return {};
    return xml.substr(ap, eq - ap);
}

std::wstring find_uwp_logo(const std::wstring& root_dir, const std::string& rel_logo) {
    if (root_dir.empty() || rel_logo.empty()) return {};
    std::wstring rel = win::utf8_to_wide(rel_logo);
    for (wchar_t& c : rel) if (c == L'/') c = L'\\';
    std::wstring full = root_dir + L"\\" + rel;
    if (file_exists_w(full)) return full;
    size_t dot = full.find_last_of(L'.');
    if (dot == std::wstring::npos) return {};
    std::wstring stem = full.substr(0, dot);
    std::wstring ext = full.substr(dot);
    const wchar_t* suffixes[] = {
        L".targetsize-24_altform-unplated",
        L".targetsize-16_altform-unplated",
        L".targetsize-24",
        L".scale-100",
        L".scale-125",
        L".scale-150",
        L".scale-200",
    };
    for (const wchar_t* suf : suffixes) {
        std::wstring cand = stem + suf + ext;
        if (file_exists_w(cand)) return cand;
    }
    return {};
}

struct PackagedStartupMeta {
    bool found = false;
    bool app_list_none = false;
    std::string display_name;
    std::string publisher;
    std::string icon_path;
};

PackagedStartupMeta resolve_packaged_startup_meta(const std::wstring& pfn) {
    PackagedStartupMeta meta;
    size_t us = pfn.rfind(L'_');
    if (us == std::wstring::npos) return meta;
    std::wstring base_prefix = pfn.substr(0, us + 1); // Name_
    std::wstring pub_suffix = pfn.substr(us);         // _PublisherId

    win::UniqueRegKey repo;
    const wchar_t* kRepoPath =
        L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages";
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, kRepoPath, 0, KEY_READ, repo.put()) != ERROR_SUCCESS) {
        return meta;
    }

    DWORD idx = 0;
    wchar_t sub[256]{};
    DWORD sub_len = 256;
    while (::RegEnumKeyExW(repo.get(), idx++, sub, &sub_len, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
        std::wstring full_name(sub, sub_len);
        sub_len = 256;
        if (full_name.size() <= base_prefix.size() + pub_suffix.size()) continue;
        if (::_wcsnicmp(full_name.c_str(), base_prefix.c_str(), base_prefix.size()) != 0) continue;
        if (::_wcsicmp(full_name.c_str() + (full_name.size() - pub_suffix.size()), pub_suffix.c_str()) != 0) continue;

        win::UniqueRegKey pkg_key;
        if (::RegOpenKeyExW(repo.get(), full_name.c_str(), 0, KEY_READ, pkg_key.put()) != ERROR_SUCCESS) continue;

        meta.found = true;
        wchar_t val[512]{};
        DWORD bytes = sizeof(val);
        DWORD type = 0;
        if (::RegQueryValueExW(pkg_key.get(), L"DisplayName", nullptr, &type,
                               reinterpret_cast<LPBYTE>(val), &bytes) == ERROR_SUCCESS &&
            type == REG_SZ) {
            meta.display_name = resolve_indirect_w(val);
        }

        std::wstring root_dir;
        bytes = sizeof(val);
        if (::RegQueryValueExW(pkg_key.get(), L"PackageRootFolder", nullptr, &type,
                               reinterpret_cast<LPBYTE>(val), &bytes) == ERROR_SUCCESS &&
            type == REG_SZ) {
            root_dir = val;
        }

        if (!root_dir.empty()) {
            std::wstring mpath = root_dir + L"\\AppxManifest.xml";
            win::UniqueHandle hm(::CreateFileW(mpath.c_str(), GENERIC_READ,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (hm) {
                LARGE_INTEGER fsz{};
                if (::GetFileSizeEx(hm.get(), &fsz) && fsz.QuadPart > 0 && fsz.QuadPart < 256 * 1024) {
                    std::string xml(static_cast<size_t>(fsz.QuadPart), '\0');
                    DWORD rd = 0;
                    if (::ReadFile(hm.get(), xml.data(), static_cast<DWORD>(xml.size()), &rd, nullptr)) {
                        xml.resize(rd);
                        if (xml.find("AppListEntry=\"none\"") != std::string::npos) {
                            meta.app_list_none = true;
                        }
                        if (meta.display_name.empty()) {
                            std::string disp = extract_xml_attr(xml, "<uap:VisualElements", "DisplayName");
                            if (disp.empty()) disp = extract_xml_tag(xml, "DisplayName");
                            meta.display_name = resolve_manifest_indirect(full_name, disp);
                        }
                        std::string pub = extract_xml_tag(xml, "PublisherDisplayName");
                        if (!pub.empty()) {
                            std::string rpub = resolve_manifest_indirect(full_name, pub);
                            if (!rpub.empty()) meta.publisher = std::move(rpub);
                        }
                        std::string logo_rel = extract_xml_attr(xml, "<uap:VisualElements", "Square44x44Logo");
                        if (logo_rel.empty()) logo_rel = extract_xml_tag(xml, "Logo");
                        std::wstring logo_full = find_uwp_logo(root_dir, logo_rel);
                        if (!logo_full.empty()) {
                            meta.icon_path = win::wide_to_utf8(logo_full);
                        }
                    }
                }
            }
        }
        break;
    }
    return meta;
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

        PackagedStartupMeta meta = resolve_packaged_startup_meta(wpfn);
        if (meta.app_list_none) {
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
                std::string fallback_name = (underscore != std::string::npos) ? pfn.substr(0, underscore) : pfn;
                item.name = !meta.display_name.empty() ? meta.display_name : fallback_name;
                item.publisher = !meta.publisher.empty() ? meta.publisher : "Microsoft Store App";
                item.target_path = meta.icon_path;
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
