#include "ktm/startup_collector.hpp"
#include "ktm/i18n.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <cstring>
#include <thread>
#include <Windows.h>
#include <ShlObj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <taskschd.h>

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

std::wstring normalize_kernel_or_system_path(const std::wstring& raw) {
    if (raw.empty()) return {};
    std::wstring p = expand_env_vars(raw);
    while (!p.empty() && (p.front() == L' ' || p.front() == L'\t')) p.erase(p.begin());
    while (!p.empty() && (p.back() == L' ' || p.back() == L'\t' || p.back() == L',')) p.pop_back();
    if (p.size() >= 2 && p.front() == L'"' && p.back() == L'"') {
        p = p.substr(1, p.size() - 2);
    }

    auto starts_with_ci = [](const std::wstring& s, const wchar_t* prefix) -> bool {
        const size_t n = std::wcslen(prefix);
        return s.size() >= n && ::_wcsnicmp(s.c_str(), prefix, n) == 0;
    };

    if (starts_with_ci(p, L"\\??\\")) {
        p = p.substr(4);
    } else if (starts_with_ci(p, L"\\SystemRoot\\")) {
        p = expand_env_vars(L"%SystemRoot%\\" + p.substr(12));
    } else if (starts_with_ci(p, L"system32\\") || starts_with_ci(p, L"syswow64\\")) {
        p = expand_env_vars(L"%SystemRoot%\\" + p);
    } else if (p.find(L'\\') == std::wstring::npos && p.find(L'/') == std::wstring::npos) {
        std::wstring cand = expand_env_vars(L"%SystemRoot%\\System32\\" + p);
        if (file_exists_w(cand)) return cand;
        std::wstring cand_exe = cand + L".exe";
        if (file_exists_w(cand_exe)) return cand_exe;
    }
    return p;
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
            return normalize_kernel_or_system_path(cmd.substr(start + 1, end - start - 1));
        }
    }

    // Unquoted command line: follow CreateProcessW search rule so paths with spaces
    // like C:\Program Files (x86)\IncrediBuild\AgentTrayIcon.exe /arg resolve cleanly.
    std::wstring rest = cmd.substr(start);
    std::wstring norm_rest = normalize_kernel_or_system_path(rest);
    if (file_exists_w(norm_rest)) {
        return norm_rest;
    }
    std::size_t pos = 0;
    while (pos < rest.size()) {
        std::size_t sp = rest.find(L' ', pos);
        std::wstring cand = normalize_kernel_or_system_path((sp == std::wstring::npos) ? rest : rest.substr(0, sp));
        if (file_exists_w(cand)) {
            return cand;
        }
        if (cand.size() < 4 || ::_wcsicmp(cand.c_str() + cand.size() - 4, L".exe") != 0) {
            std::wstring with_exe = cand + L".exe";
            if (file_exists_w(with_exe)) {
                return with_exe;
            }
        }
        if (sp == std::wstring::npos) break;
        pos = sp + 1;
    }

    auto end = rest.find(L' ');
    return normalize_kernel_or_system_path((end == std::wstring::npos) ? rest : rest.substr(0, end));
}

struct ScopedComInit {
    bool should_uninit = false;
    ScopedComInit() {
        HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (hr == S_OK || hr == S_FALSE) {
            should_uninit = true;
        }
    }
    ~ScopedComInit() {
        if (should_uninit) {
            ::CoUninitialize();
        }
    }
};

std::wstring resolve_lnk_target(const std::wstring& lnk_path) {
    if (lnk_path.size() < 4 || ::_wcsicmp(lnk_path.c_str() + lnk_path.size() - 4, L".lnk") != 0) {
        return {};
    }
    IShellLinkW* psl = nullptr;
    HRESULT hr = ::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_IShellLinkW, reinterpret_cast<void**>(&psl));
    if (FAILED(hr) || !psl) return {};

    std::wstring result;
    IPersistFile* ppf = nullptr;
    if (SUCCEEDED(psl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&ppf))) && ppf) {
        if (SUCCEEDED(ppf->Load(lnk_path.c_str(), STGM_READ))) {
            wchar_t target[MAX_PATH]{};
            if (SUCCEEDED(psl->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH)) && target[0]) {
                result = expand_env_vars(target);
            }
        }
        ppf->Release();
    }
    psl->Release();
    return result;
}

bool query_startup_approved(HKEY root, const wchar_t* approved_subkey, const std::wstring& value_name) {
    if (!approved_subkey) return true;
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
    const char* location_label,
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
        DWORD data_len = sizeof(val_data) - sizeof(wchar_t);
        DWORD type = 0;
        LONG rc = ::RegEnumValueW(key.get(), idx++, val_name, &name_len, nullptr, &type, val_data, &data_len);
        if (rc == ERROR_NO_MORE_ITEMS) {
            break;
        }
        if (rc == ERROR_MORE_DATA) {
            continue;
        }
        if (rc != ERROR_SUCCESS) {
            break;
        }
        if (type != REG_SZ && type != REG_EXPAND_SZ) {
            continue;
        }
        std::wstring wname(val_name, name_len);
        const std::size_t wchar_cnt = data_len / sizeof(wchar_t);
        const auto* wptr = reinterpret_cast<const wchar_t*>(val_data);
        std::size_t actual_len = 0;
        while (actual_len < wchar_cnt && wptr[actual_len] != L'\0') {
            ++actual_len;
        }
        std::wstring wcmd(wptr, actual_len);
        std::wstring wexe = extract_exe_from_command(wcmd);

        StartupAppInfo item;
        item.registry_value_name = win::wide_to_utf8(wname);
        item.id = std::string(id_prefix) + ":" + item.registry_value_name;
        item.command = win::wide_to_utf8(wcmd);
        item.target_path = win::wide_to_utf8(wexe);
        item.location = location_label;
        item.source = source;
        item.enabled = query_startup_approved(root, approved_subkey, wname);
        item.can_toggle = (approved_subkey != nullptr);
        item.can_delete = true;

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
    const char* location_label,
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
        std::wstring resolved = resolve_lnk_target(full_path);
        std::wstring inspect_path = resolved.empty() ? full_path : resolved;

        StartupAppInfo item;
        item.registry_value_name = win::wide_to_utf8(fname);
        item.id = std::string(id_prefix) + ":" + item.registry_value_name;
        item.command = win::wide_to_utf8(full_path);
        item.target_path = win::wide_to_utf8(inspect_path);
        item.location = location_label;
        item.source = source;
        item.enabled = query_startup_approved(
            approved_root,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder",
            fname);
        item.can_toggle = true;
        item.can_delete = true;

        auto ver = win::query_file_version_strings(inspect_path);
        if (!ver.file_description.empty()) {
            item.name = ver.file_description;
        } else {
            // Strip .lnk suffix for cleaner display
            std::string display = item.registry_value_name;
            if (display.size() > 4 && win::to_lower_ascii(display.substr(display.size() - 4)) == ".lnk") {
                display.resize(display.size() - 4);
            }
            item.name = std::move(display);
        }
        item.publisher = ver.company_name;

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
        DWORD bytes = sizeof(val) - sizeof(wchar_t);
        DWORD type = 0;
        if (::RegQueryValueExW(pkg_key.get(), L"DisplayName", nullptr, &type,
                               reinterpret_cast<LPBYTE>(val), &bytes) == ERROR_SUCCESS &&
            type == REG_SZ) {
            val[bytes / sizeof(wchar_t)] = L'\0';
            meta.display_name = resolve_indirect_w(val);
        }

        std::wstring root_dir;
        bytes = sizeof(val) - sizeof(wchar_t);
        if (::RegQueryValueExW(pkg_key.get(), L"PackageRootFolder", nullptr, &type,
                               reinterpret_cast<LPBYTE>(val), &bytes) == ERROR_SUCCESS &&
            type == REG_SZ) {
            val[bytes / sizeof(wchar_t)] = L'\0';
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
                item.location = "AppModel\\" + item.registry_value_name;
                item.source = StartupSource::PackagedApp;
                item.enabled = (state == 2 || state == 4);
                item.can_toggle = true;
                item.can_delete = false;
                out.push_back(std::move(item));
            }
        }
    }
}

// ==================== Scheduled Tasks (Boot / Logon / Session) ====================

void enum_task_folder_recursive(ITaskFolder* folder, int depth, std::vector<StartupAppInfo>& out) {
    if (!folder || depth > 8) return;

    IRegisteredTaskCollection* tasks = nullptr;
    if (SUCCEEDED(folder->GetTasks(TASK_ENUM_HIDDEN, &tasks)) && tasks) {
        LONG count = 0;
        if (SUCCEEDED(tasks->get_Count(&count))) {
            for (LONG i = 1; i <= count; ++i) {
                VARIANT idx;
                ::VariantInit(&idx);
                idx.vt = VT_I4;
                idx.lVal = i;
                IRegisteredTask* task = nullptr;
                if (SUCCEEDED(tasks->get_Item(idx, &task)) && task) {
                    ITaskDefinition* def = nullptr;
                    if (SUCCEEDED(task->get_Definition(&def)) && def) {
                        bool is_startup_trigger = false;
                        ITriggerCollection* triggers = nullptr;
                        if (SUCCEEDED(def->get_Triggers(&triggers)) && triggers) {
                            LONG tcount = 0;
                            if (SUCCEEDED(triggers->get_Count(&tcount))) {
                                for (LONG ti = 1; ti <= tcount; ++ti) {
                                    ITrigger* trig = nullptr;
                                    if (SUCCEEDED(triggers->get_Item(ti, &trig)) && trig) {
                                        TASK_TRIGGER_TYPE2 ttype = TASK_TRIGGER_EVENT;
                                        if (SUCCEEDED(trig->get_Type(&ttype))) {
                                            if (ttype == TASK_TRIGGER_BOOT ||
                                                ttype == TASK_TRIGGER_LOGON ||
                                                ttype == TASK_TRIGGER_SESSION_STATE_CHANGE) {
                                                is_startup_trigger = true;
                                            }
                                        }
                                        trig->Release();
                                    }
                                    if (is_startup_trigger) break;
                                }
                            }
                            triggers->Release();
                        }

                        if (is_startup_trigger) {
                            std::wstring exec_path;
                            std::wstring exec_args;
                            IActionCollection* actions = nullptr;
                            if (SUCCEEDED(def->get_Actions(&actions)) && actions) {
                                LONG acount = 0;
                                if (SUCCEEDED(actions->get_Count(&acount))) {
                                    for (LONG ai = 1; ai <= acount; ++ai) {
                                        IAction* act = nullptr;
                                        if (SUCCEEDED(actions->get_Item(ai, &act)) && act) {
                                            TASK_ACTION_TYPE atype = TASK_ACTION_EXEC;
                                            if (SUCCEEDED(act->get_Type(&atype)) && atype == TASK_ACTION_EXEC) {
                                                IExecAction* exec = nullptr;
                                                if (SUCCEEDED(act->QueryInterface(IID_IExecAction, reinterpret_cast<void**>(&exec))) && exec) {
                                                    BSTR bp = nullptr;
                                                    BSTR ba = nullptr;
                                                    if (SUCCEEDED(exec->get_Path(&bp)) && bp) {
                                                        exec_path = bp;
                                                        ::SysFreeString(bp);
                                                    }
                                                    if (SUCCEEDED(exec->get_Arguments(&ba)) && ba) {
                                                        exec_args = ba;
                                                        ::SysFreeString(ba);
                                                    }
                                                    exec->Release();
                                                }
                                            }
                                            act->Release();
                                        }
                                        if (!exec_path.empty()) break;
                                    }
                                }
                                actions->Release();
                            }

                            BSTR bname = nullptr;
                            BSTR bpath = nullptr;
                            std::wstring wname, wtask_path;
                            if (SUCCEEDED(task->get_Name(&bname)) && bname) {
                                wname = bname;
                                ::SysFreeString(bname);
                            }
                            if (SUCCEEDED(task->get_Path(&bpath)) && bpath) {
                                wtask_path = bpath;
                                ::SysFreeString(bpath);
                            }

                            VARIANT_BOOL venabled = VARIANT_FALSE;
                            task->get_Enabled(&venabled);

                            std::wstring author;
                            IRegistrationInfo* rinfo = nullptr;
                            if (SUCCEEDED(def->get_RegistrationInfo(&rinfo)) && rinfo) {
                                BSTR bauthor = nullptr;
                                if (SUCCEEDED(rinfo->get_Author(&bauthor)) && bauthor) {
                                    author = bauthor;
                                    ::SysFreeString(bauthor);
                                }
                                rinfo->Release();
                            }

                            std::wstring wexe = extract_exe_from_command(exec_path);
                            std::wstring wcmd = exec_path;
                            if (!exec_args.empty()) {
                                wcmd += L" " + exec_args;
                            }

                            StartupAppInfo item;
                            item.registry_value_name = win::wide_to_utf8(wtask_path);
                            item.id = "TASK:" + item.registry_value_name;
                            item.name = win::wide_to_utf8(wname);
                            item.command = win::wide_to_utf8(wcmd);
                            item.target_path = win::wide_to_utf8(wexe);
                            item.location = item.registry_value_name;
                            item.source = StartupSource::ScheduledTask;
                            item.enabled = (venabled == VARIANT_TRUE);
                            item.can_toggle = true;
                            item.can_delete = true;

                            if (!wexe.empty()) {
                                auto ver = win::query_file_version_strings(wexe);
                                if (!ver.company_name.empty()) {
                                    item.publisher = ver.company_name;
                                }
                            }
                            if (item.publisher.empty() && !author.empty()) {
                                item.publisher = resolve_indirect_w(author.c_str());
                                if (item.publisher.empty()) {
                                    item.publisher = win::wide_to_utf8(author);
                                }
                            }

                            out.push_back(std::move(item));
                        }
                        def->Release();
                    }
                    task->Release();
                }
            }
        }
        tasks->Release();
    }

    ITaskFolderCollection* sub_folders = nullptr;
    if (SUCCEEDED(folder->GetFolders(0, &sub_folders)) && sub_folders) {
        LONG fcount = 0;
        if (SUCCEEDED(sub_folders->get_Count(&fcount))) {
            for (LONG i = 1; i <= fcount; ++i) {
                VARIANT idx;
                ::VariantInit(&idx);
                idx.vt = VT_I4;
                idx.lVal = i;
                ITaskFolder* sub = nullptr;
                if (SUCCEEDED(sub_folders->get_Item(idx, &sub)) && sub) {
                    enum_task_folder_recursive(sub, depth + 1, out);
                    sub->Release();
                }
            }
        }
        sub_folders->Release();
    }
}

void scan_scheduled_tasks(std::vector<StartupAppInfo>& out) {
    ITaskService* service = nullptr;
    HRESULT hr = ::CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_ITaskService, reinterpret_cast<void**>(&service));
    if (FAILED(hr) || !service) return;

    VARIANT empty;
    ::VariantInit(&empty);
    if (SUCCEEDED(service->Connect(empty, empty, empty, empty))) {
        ITaskFolder* root = nullptr;
        BSTR root_path = ::SysAllocString(L"\\");
        if (root_path) {
            if (SUCCEEDED(service->GetFolder(root_path, &root)) && root) {
                enum_task_folder_recursive(root, 0, out);
                root->Release();
            }
            ::SysFreeString(root_path);
        }
    }
    service->Release();
}

// ==================== Auto-Start Services & Boot/System Drivers ====================

void scan_scm_entries(DWORD service_type, bool is_driver, std::vector<StartupAppInfo>& out) {
    win::UniqueServiceHandle scm(::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE));
    if (!scm) return;

    DWORD bytes_needed = 0;
    DWORD count = 0;
    DWORD resume = 0;
    ::EnumServicesStatusExW(scm.get(), SC_ENUM_PROCESS_INFO, service_type, SERVICE_STATE_ALL,
                            nullptr, 0, &bytes_needed, &count, &resume, nullptr);
    if (bytes_needed == 0) return;

    std::vector<uint8_t> buf(bytes_needed + 4096);
    resume = 0;
    if (!::EnumServicesStatusExW(scm.get(), SC_ENUM_PROCESS_INFO, service_type, SERVICE_STATE_ALL,
                                 buf.data(), static_cast<DWORD>(buf.size()), &bytes_needed, &count, &resume, nullptr)) {
        return;
    }

    const auto* entries = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
    std::vector<uint8_t> cfg_buf(4096);

    for (DWORD i = 0; i < count; ++i) {
        const wchar_t* sname = entries[i].lpServiceName;
        const wchar_t* dname = entries[i].lpDisplayName;
        if (!sname || !sname[0]) continue;

        win::UniqueServiceHandle svc(::OpenServiceW(scm.get(), sname, SERVICE_QUERY_CONFIG));
        if (!svc) continue;

        DWORD cfg_needed = 0;
        if (!::QueryServiceConfigW(svc.get(), reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(cfg_buf.data()),
                                   static_cast<DWORD>(cfg_buf.size()), &cfg_needed)) {
            if (::GetLastError() == ERROR_INSUFFICIENT_BUFFER && cfg_needed > cfg_buf.size()) {
                cfg_buf.resize(cfg_needed);
                if (!::QueryServiceConfigW(svc.get(), reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(cfg_buf.data()),
                                           static_cast<DWORD>(cfg_buf.size()), &cfg_needed)) {
                    continue;
                }
            } else {
                continue;
            }
        }

        const auto* cfg = reinterpret_cast<const QUERY_SERVICE_CONFIGW*>(cfg_buf.data());
        const DWORD st = cfg->dwStartType;

        if (is_driver) {
            if (st != SERVICE_BOOT_START && st != SERVICE_SYSTEM_START && st != SERVICE_AUTO_START) {
                continue;
            }
        } else {
            if (st != SERVICE_AUTO_START && st != SERVICE_DISABLED) {
                continue;
            }
        }

        bool delayed = false;
        if (!is_driver && st == SERVICE_AUTO_START) {
            SERVICE_DELAYED_AUTO_START_INFO dinfo{};
            DWORD dneeded = 0;
            if (::QueryServiceConfig2W(svc.get(), SERVICE_CONFIG_DELAYED_AUTO_START_INFO,
                                       reinterpret_cast<LPBYTE>(&dinfo), sizeof(dinfo), &dneeded)) {
                delayed = (dinfo.fDelayedAutostart != FALSE);
            }
        }

        std::wstring raw_bin = cfg->lpBinaryPathName ? cfg->lpBinaryPathName : L"";
        std::wstring wexe = extract_exe_from_command(raw_bin);

        StartupAppInfo item;
        item.registry_value_name = win::wide_to_utf8(sname);
        item.id = (is_driver ? "DRV:" : "SVC:") + item.registry_value_name;
        std::string resolved_name = (dname && dname[0]) ? resolve_indirect_w(dname) : std::string{};
        item.name = !resolved_name.empty() ? std::move(resolved_name) : item.registry_value_name;
        item.command = win::wide_to_utf8(raw_bin);
        item.target_path = win::wide_to_utf8(wexe);
        item.location = std::string(is_driver ? KTMT("Driver: ") : KTMT("Service: ")) + item.registry_value_name;
        item.source = is_driver ? StartupSource::BootDriver : StartupSource::AutoStartService;

        if (is_driver) {
            item.enabled = true;
            if (st == SERVICE_BOOT_START) item.status_detail = KTMT("Boot start");
            else if (st == SERVICE_SYSTEM_START) item.status_detail = KTMT("System start");
            else item.status_detail = KTMT("Auto start");
            item.can_toggle = (st == SERVICE_AUTO_START);
            item.can_delete = false;
        } else {
            item.enabled = (st == SERVICE_AUTO_START);
            if (!item.enabled) item.status_detail = KTMT("Disabled");
            else item.status_detail = delayed ? KTMT("Auto (delayed)") : KTMT("Auto start");
            item.can_toggle = true;
            item.can_delete = false;
        }

        if (!wexe.empty()) {
            auto ver = win::query_file_version_strings(wexe);
            item.publisher = ver.company_name;
        }

        out.push_back(std::move(item));
    }
}

// ==================== System Boot / Winlogon / IFEO / AppInit / BootExecute ====================

void scan_winlogon_entries(std::vector<StartupAppInfo>& out) {
    struct Probe {
        HKEY root;
        const wchar_t* subkey;
        const wchar_t* val_name;
        const char* loc;
    };
    static const Probe kProbes[] = {
        {HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", L"Userinit", "HKLM\\...\\Winlogon\\Userinit"},
        {HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", L"Shell", "HKLM\\...\\Winlogon\\Shell"},
        {HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", L"Taskman", "HKLM\\...\\Winlogon\\Taskman"},
        {HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", L"AppSetup", "HKLM\\...\\Winlogon\\AppSetup"},
        {HKEY_CURRENT_USER,  L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", L"Shell", "HKCU\\...\\Winlogon\\Shell"},
    };

    for (const auto& p : kProbes) {
        win::UniqueRegKey key;
        if (::RegOpenKeyExW(p.root, p.subkey, 0, KEY_READ, key.put()) != ERROR_SUCCESS) continue;

        wchar_t buf[1024]{};
        DWORD bytes = sizeof(buf) - sizeof(wchar_t);
        DWORD type = 0;
        if (::RegQueryValueExW(key.get(), p.val_name, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bytes) != ERROR_SUCCESS ||
            (type != REG_SZ && type != REG_EXPAND_SZ)) {
            continue;
        }
        buf[bytes / sizeof(wchar_t)] = L'\0';
        std::wstring raw(buf);
        // Split comma-separated entries (e.g. Userinit = "C:\Windows\system32\userinit.exe,")
        size_t pos = 0;
        int part_idx = 0;
        while (pos < raw.size()) {
            size_t comma = raw.find(L',', pos);
            std::wstring seg = (comma == std::wstring::npos) ? raw.substr(pos) : raw.substr(pos, comma - pos);
            while (!seg.empty() && (seg.front() == L' ' || seg.front() == L'\t')) seg.erase(seg.begin());
            while (!seg.empty() && (seg.back() == L' ' || seg.back() == L'\t')) seg.pop_back();
            if (!seg.empty()) {
                std::wstring wexe = extract_exe_from_command(seg);
                StartupAppInfo item;
                item.registry_value_name = win::wide_to_utf8(p.val_name);
                item.id = std::string("WL:") + p.loc + ":" + std::to_string(part_idx++);
                item.command = win::wide_to_utf8(seg);
                item.target_path = win::wide_to_utf8(wexe);
                item.location = p.loc;
                item.source = StartupSource::Winlogon;
                item.enabled = true;
                item.status_detail = KTMT("System boot");
                item.can_toggle = false;
                item.can_delete = false;
                if (!wexe.empty()) {
                    auto ver = win::query_file_version_strings(wexe);
                    item.name = !ver.file_description.empty() ? ver.file_description : item.registry_value_name;
                    item.publisher = ver.company_name;
                } else {
                    item.name = item.registry_value_name + " (" + item.command + ")";
                }
                out.push_back(std::move(item));
            }
            if (comma == std::wstring::npos) break;
            pos = comma + 1;
        }
    }
}

void scan_ifeo_debuggers(std::vector<StartupAppInfo>& out) {
    win::UniqueRegKey root;
    const wchar_t* kPath = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options";
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, kPath, 0, KEY_READ, root.put()) != ERROR_SUCCESS) return;

    DWORD idx = 0;
    wchar_t sub[256]{};
    DWORD sub_len = 256;
    while (::RegEnumKeyExW(root.get(), idx++, sub, &sub_len, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
        std::wstring exe_key(sub, sub_len);
        sub_len = 256;

        win::UniqueRegKey k;
        if (::RegOpenKeyExW(root.get(), exe_key.c_str(), 0, KEY_READ, k.put()) != ERROR_SUCCESS) continue;

        wchar_t dbg[1024]{};
        DWORD bytes = sizeof(dbg) - sizeof(wchar_t);
        DWORD type = 0;
        if (::RegQueryValueExW(k.get(), L"Debugger", nullptr, &type, reinterpret_cast<LPBYTE>(dbg), &bytes) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ) && bytes >= sizeof(wchar_t)) {
            dbg[bytes / sizeof(wchar_t)] = L'\0';
            if (!dbg[0]) continue;
            std::wstring wdbg(dbg);
            std::wstring wexe = extract_exe_from_command(wdbg);

            StartupAppInfo item;
            item.registry_value_name = win::wide_to_utf8(exe_key);
            item.id = "IFEO:" + item.registry_value_name;
            item.name = item.registry_value_name + KTMT(" (IFEO)");
            item.command = win::wide_to_utf8(wdbg);
            item.target_path = win::wide_to_utf8(wexe);
            item.location = "IFEO\\" + item.registry_value_name + "\\Debugger";
            item.source = StartupSource::ImageFileExecution;
            item.enabled = true;
            item.status_detail = KTMT("Hijacked");
            item.can_toggle = false;
            item.can_delete = true;
            if (!wexe.empty()) {
                auto ver = win::query_file_version_strings(wexe);
                item.publisher = ver.company_name;
            }
            out.push_back(std::move(item));
        }
    }
}

void scan_appinit_dlls(std::vector<StartupAppInfo>& out) {
    struct Probe {
        const wchar_t* subkey;
        const char* loc;
        const char* id_prefix;
    };
    static constexpr Probe kProbes[] = {
        {L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Windows", "HKLM\\...\\Windows\\AppInit_DLLs", "APPINIT"},
        {L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows NT\\CurrentVersion\\Windows", "HKLM\\...\\WOW6432\\AppInit_DLLs", "APPINIT32"},
    };
    for (const auto& p : kProbes) {
        win::UniqueRegKey key;
        if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, p.subkey, 0, KEY_READ, key.put()) != ERROR_SUCCESS) continue;

        wchar_t dlls[2048]{};
        DWORD bytes = sizeof(dlls) - sizeof(wchar_t);
        DWORD type = 0;
        if (::RegQueryValueExW(key.get(), L"AppInit_DLLs", nullptr, &type, reinterpret_cast<LPBYTE>(dlls), &bytes) != ERROR_SUCCESS ||
            (type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(wchar_t)) {
            continue;
        }
        dlls[bytes / sizeof(wchar_t)] = L'\0';
        if (!dlls[0]) continue;
        DWORD load_flag = 0;
        DWORD flag_bytes = sizeof(load_flag);
        DWORD flag_type = 0;
        ::RegQueryValueExW(key.get(), L"LoadAppInit_DLLs", nullptr, &flag_type,
                           reinterpret_cast<LPBYTE>(&load_flag), &flag_bytes);

        std::wstring raw(dlls);
        size_t pos = 0;
        int idx = 0;
        while (pos < raw.size()) {
            size_t sep = raw.find_first_of(L", ", pos);
            std::wstring seg = (sep == std::wstring::npos) ? raw.substr(pos) : raw.substr(pos, sep - pos);
            if (!seg.empty()) {
                std::wstring wpath = normalize_kernel_or_system_path(seg);
                StartupAppInfo item;
                item.registry_value_name = win::wide_to_utf8(seg);
                item.id = std::string(p.id_prefix) + ":" + std::to_string(idx++) + ":" + item.registry_value_name;
                item.command = win::wide_to_utf8(seg);
                item.target_path = win::wide_to_utf8(wpath);
                item.location = p.loc;
                item.source = StartupSource::AppInitDll;
                item.enabled = (load_flag != 0);
                item.can_toggle = false;
                item.can_delete = false;
                auto ver = win::query_file_version_strings(wpath);
                item.name = !ver.file_description.empty() ? ver.file_description : item.registry_value_name;
                item.publisher = ver.company_name;
                out.push_back(std::move(item));
            }
            if (sep == std::wstring::npos) break;
            pos = sep + 1;
        }
    }
}

void scan_boot_execute(std::vector<StartupAppInfo>& out) {
    win::UniqueRegKey key;
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager",
                        0, KEY_READ, key.put()) != ERROR_SUCCESS) {
        return;
    }
    wchar_t buf[2048]{};
    DWORD bytes = sizeof(buf) - 2 * sizeof(wchar_t);
    DWORD type = 0;
    if (::RegQueryValueExW(key.get(), L"BootExecute", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bytes) != ERROR_SUCCESS ||
        type != REG_MULTI_SZ) {
        return;
    }
    const std::size_t wlen = bytes / sizeof(wchar_t);
    buf[wlen] = L'\0';
    buf[wlen + 1] = L'\0';
    const wchar_t* cur = buf;
    const wchar_t* end = buf + wlen;
    int idx = 0;
    while (cur < end && *cur) {
        std::wstring entry(cur);
        cur += entry.size() + 1;
        std::wstring wexe = extract_exe_from_command(entry);
        StartupAppInfo item;
        item.registry_value_name = win::wide_to_utf8(entry);
        item.id = "BOOTEXEC:" + std::to_string(idx++);
        item.name = item.registry_value_name;
        item.command = item.registry_value_name;
        item.target_path = win::wide_to_utf8(wexe);
        item.location = "HKLM\\...\\Session Manager\\BootExecute";
        item.source = StartupSource::BootExecute;
        item.enabled = true;
        item.status_detail = KTMT("Boot execute");
        item.can_toggle = false;
        item.can_delete = false;
        if (!wexe.empty()) {
            auto ver = win::query_file_version_strings(wexe);
            item.publisher = ver.company_name;
        }
        out.push_back(std::move(item));
    }
}

} // namespace

void StartupCollector::collect(std::vector<StartupAppInfo>& out_items) {
    out_items.clear();

    std::vector<StartupAppInfo> items_logon;
    std::vector<StartupAppInfo> items_packaged;
    std::vector<StartupAppInfo> items_tasks;
    std::vector<StartupAppInfo> items_services;
    std::vector<StartupAppInfo> items_drivers;

    // Run independent heavy scans concurrently across threads.
    // Each thread touching COM initializes its own MTA apartment via ScopedComInit.
    std::thread t_tasks([&items_tasks]() {
        ScopedComInit com_guard;
        scan_scheduled_tasks(items_tasks);
    });
    std::thread t_services([&items_services]() {
        scan_scm_entries(SERVICE_WIN32, false, items_services);
    });
    std::thread t_drivers([&items_drivers]() {
        scan_scm_entries(SERVICE_DRIVER, true, items_drivers);
    });
    std::thread t_packaged([&items_packaged]() {
        scan_packaged_startup_tasks(items_packaged);
    });

    {
        ScopedComInit com_guard;
        // 1. Logon: Registry Run / RunOnce / Policies / Startup Folders
        scan_run_key(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run",
            StartupSource::RegistryCurrentUser,
            "HKCU_RUN",
            "HKCU\\...\\Run",
            items_logon);

        scan_run_key(
            HKEY_LOCAL_MACHINE,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run",
            StartupSource::RegistryLocalMachine,
            "HKLM_RUN",
            "HKLM\\...\\Run",
            items_logon);

        scan_run_key(
            HKEY_LOCAL_MACHINE,
            L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run",
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run32",
            StartupSource::RegistryLocalMachineWow64,
            "HKLM_RUN32",
            "HKLM\\...\\WOW6432\\Run",
            items_logon);

        scan_run_key(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
            nullptr,
            StartupSource::RegistryCurrentUserRunOnce,
            "HKCU_RUNONCE",
            "HKCU\\...\\RunOnce",
            items_logon);

        scan_run_key(
            HKEY_LOCAL_MACHINE,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
            nullptr,
            StartupSource::RegistryLocalMachineRunOnce,
            "HKLM_RUNONCE",
            "HKLM\\...\\RunOnce",
            items_logon);

        scan_run_key(
            HKEY_LOCAL_MACHINE,
            L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
            nullptr,
            StartupSource::RegistryLocalMachineWow64RunOnce,
            "HKLM_RUNONCE32",
            "HKLM\\...\\WOW6432\\RunOnce",
            items_logon);

        scan_run_key(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer\\Run",
            nullptr,
            StartupSource::PolicyRunCurrentUser,
            "HKCU_POL_RUN",
            "HKCU\\...\\Policies\\Run",
            items_logon);

        scan_run_key(
            HKEY_LOCAL_MACHINE,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer\\Run",
            nullptr,
            StartupSource::PolicyRunLocalMachine,
            "HKLM_POL_RUN",
            "HKLM\\...\\Policies\\Run",
            items_logon);

        scan_startup_folder(FOLDERID_Startup, HKEY_CURRENT_USER, StartupSource::StartupFolderCurrentUser,
                            "DIR_CU", KTMT("User Startup Folder"), items_logon);
        scan_startup_folder(FOLDERID_CommonStartup, HKEY_LOCAL_MACHINE, StartupSource::StartupFolderCommon,
                            "DIR_LM", KTMT("Common Startup Folder"), items_logon);

        // 6. System Boot / Winlogon / IFEO / AppInit / BootExecute
        scan_winlogon_entries(items_logon);
        scan_ifeo_debuggers(items_logon);
        scan_appinit_dlls(items_logon);
        scan_boot_execute(items_logon);
    }

    if (t_tasks.joinable()) t_tasks.join();
    if (t_services.joinable()) t_services.join();
    if (t_drivers.joinable()) t_drivers.join();
    if (t_packaged.joinable()) t_packaged.join();

    out_items.reserve(items_logon.size() + items_packaged.size() +
                      items_tasks.size() + items_services.size() + items_drivers.size());
    auto append = [&](std::vector<StartupAppInfo>& src) {
        out_items.insert(out_items.end(),
                         std::make_move_iterator(src.begin()),
                         std::make_move_iterator(src.end()));
    };
    append(items_logon);
    append(items_packaged);
    append(items_tasks);
    append(items_services);
    append(items_drivers);

    std::sort(out_items.begin(), out_items.end(),
              [](const StartupAppInfo& a, const StartupAppInfo& b) {
                  return win::to_lower_ascii(a.name) < win::to_lower_ascii(b.name);
              });
}

} // namespace ktm
