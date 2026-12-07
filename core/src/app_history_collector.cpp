#include "ktm/app_history_collector.hpp"
#include "ktm/win_utils.hpp"

#include <Windows.h>
#include <powrprof.h>
#include <shlwapi.h>
#ifndef JET_UNICODE
#define JET_UNICODE
#endif
#include <esent.h>

#include <algorithm>
#include <unordered_set>

namespace ktm {

namespace {

// Extract friendly package base name from PackageFullName (Name_Version_Arch_ResourceId_PublisherId)
std::string extract_package_base_name(const std::string& full_name) {
    auto pos = full_name.find('_');
    if (pos == std::string::npos) {
        return full_name;
    }
    return full_name.substr(0, pos);
}

std::string resolve_indirect_string(const wchar_t* raw) {
    if (!raw || !raw[0]) return {};
    if (raw[0] == L'@') {
        wchar_t out[512]{};
        if (SUCCEEDED(::SHLoadIndirectString(raw, out, static_cast<UINT>(_countof(out)), nullptr)) && out[0]) {
            return win::wide_to_utf8(out);
        }
    }
    return {};
}

std::string resolve_manifest_indirect(const std::wstring& full_name, const std::string& raw_val) {
    if (raw_val.empty()) return {};
    if (raw_val.rfind("ms-resource:", 0) == 0) {
        std::string res = raw_val.substr(12);
        while (!res.empty() && res[0] == '/') res.erase(res.begin());
        const std::string pkg_base = extract_package_base_name(win::wide_to_utf8(full_name));
        std::wstring spec1 = L"@{" + full_name + L"?ms-resource://" + win::utf8_to_wide(pkg_base) + L"/" + win::utf8_to_wide(res) + L"}";
        if (auto r1 = resolve_indirect_string(spec1.c_str()); !r1.empty()) return r1;
        std::wstring spec2 = L"@{" + full_name + L"?ms-resource://" + win::utf8_to_wide(pkg_base) + L"/Resources/" + win::utf8_to_wide(res) + L"}";
        if (auto r2 = resolve_indirect_string(spec2.c_str()); !r2.empty()) return r2;
        return {};
    }
    if (raw_val[0] == '@') {
        return resolve_indirect_string(win::utf8_to_wide(raw_val).c_str());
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

bool file_exists_w(const std::wstring& p) {
    DWORD a = ::GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring find_best_uwp_logo(const std::wstring& root_dir, const std::string& rel_logo) {
    if (root_dir.empty() || rel_logo.empty()) return {};
    std::wstring rel_w = win::utf8_to_wide(rel_logo);
    for (wchar_t& c : rel_w) {
        if (c == L'/') c = L'\\';
    }
    std::wstring full = root_dir + L"\\" + rel_w;
    if (file_exists_w(full)) return full;

    const size_t dot = full.find_last_of(L'.');
    if (dot == std::wstring::npos) return {};
    const std::wstring stem = full.substr(0, dot);
    const std::wstring ext = full.substr(dot);

    const wchar_t* suffixes[] = {
        L".targetsize-24_altform-unplated",
        L".targetsize-16_altform-unplated",
        L".targetsize-24",
        L".targetsize-16",
        L".scale-100",
        L".scale-125",
        L".scale-150",
        L".scale-200",
        L".scale-100_contrast-black",
        L".scale-100_contrast-white",
    };
    for (const wchar_t* suf : suffixes) {
        std::wstring cand = stem + suf + ext;
        if (file_exists_w(cand)) return cand;
    }

    // Fallback glob under logo stem directory
    std::wstring glob = stem + L"*" + ext;
    WIN32_FIND_DATAW fd{};
    HANDLE hf = ::FindFirstFileW(glob.c_str(), &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        const size_t slash = stem.find_last_of(L'\\');
        std::wstring dir = (slash == std::wstring::npos) ? root_dir : stem.substr(0, slash);
        std::wstring found = dir + L"\\" + fd.cFileName;
        ::FindClose(hf);
        if (file_exists_w(found)) return found;
    }
    return {};
}

struct ManifestMeta {
    bool has_applications = false;
    bool is_framework = false;
    std::string display_name;
    std::string publisher_display_name;
    std::string logo_rel;
};

ManifestMeta parse_appx_manifest(const std::wstring& root_dir, const std::wstring& full_name) {
    ManifestMeta meta;
    std::wstring mpath = root_dir + L"\\AppxManifest.xml";
    win::UniqueHandle h(::CreateFileW(mpath.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h) return meta;
    LARGE_INTEGER fsz{};
    if (!::GetFileSizeEx(h.get(), &fsz) || fsz.QuadPart <= 0 || fsz.QuadPart > 256 * 1024) {
        return meta;
    }
    std::string xml(static_cast<size_t>(fsz.QuadPart), '\0');
    DWORD rd = 0;
    if (!::ReadFile(h.get(), xml.data(), static_cast<DWORD>(xml.size()), &rd, nullptr)) {
        return meta;
    }
    xml.resize(rd);

    const std::string fw = extract_xml_tag(xml, "Framework");
    if (fw == "true" || fw == "True") {
        meta.is_framework = true;
    }
    meta.has_applications = (xml.find("<Applications") != std::string::npos &&
                             xml.find("<Application ") != std::string::npos);

    std::string disp = extract_xml_attr(xml, "<uap:VisualElements", "DisplayName");
    if (disp.empty()) disp = extract_xml_tag(xml, "DisplayName");
    meta.display_name = resolve_manifest_indirect(full_name, disp);

    std::string pub = extract_xml_tag(xml, "PublisherDisplayName");
    meta.publisher_display_name = resolve_manifest_indirect(full_name, pub);

    meta.logo_rel = extract_xml_attr(xml, "<uap:VisualElements", "Square44x44Logo");
    if (meta.logo_rel.empty()) {
        meta.logo_rel = extract_xml_attr(xml, "<VisualElements", "Square44x44Logo");
    }
    if (meta.logo_rel.empty()) {
        meta.logo_rel = extract_xml_tag(xml, "Logo");
    }
    return meta;
}

uint64_t query_cpu_cycles_per_ms() noexcept {
    // Windows SRUM ForegroundCycleTime/BackgroundCycleTime scale against CPU nominal/base MaxMhz
    struct KtmProcessorPowerInfo {
        ULONG Number;
        ULONG MaxMhz;
        ULONG CurrentMhz;
        ULONG MhzLimit;
        ULONG MaxIdleState;
        ULONG CurrentIdleState;
    };
    SYSTEM_INFO si{};
    ::GetNativeSystemInfo(&si);
    const DWORD ncpu = (si.dwNumberOfProcessors > 0 && si.dwNumberOfProcessors <= 256)
                           ? si.dwNumberOfProcessors
                           : 1;
    std::vector<KtmProcessorPowerInfo> ppi(ncpu);
    if (::CallNtPowerInformation(ProcessorInformation, nullptr, 0,
                                 ppi.data(), static_cast<ULONG>(ppi.size() * sizeof(KtmProcessorPowerInfo))) == 0 &&
        ppi[0].MaxMhz >= 200) {
        return static_cast<uint64_t>(ppi[0].MaxMhz) * 1000ULL;
    }

    win::UniqueRegKey key;
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                        L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                        0, KEY_READ, key.put()) == ERROR_SUCCESS) {
        DWORD mhz = 0;
        DWORD sz = sizeof(mhz);
        DWORD type = 0;
        if (::RegQueryValueExW(key.get(), L"~MHz", nullptr, &type,
                               reinterpret_cast<LPBYTE>(&mhz), &sz) == ERROR_SUCCESS &&
            type == REG_DWORD && mhz >= 200) {
            return static_cast<uint64_t>(mhz) * 1000ULL;
        }
    }
    return 2500000ULL;
}

std::wstring nt_device_path_to_dos_path(const std::wstring& nt_path) {
    if (nt_path.size() >= 2 && nt_path[1] == L':') {
        return nt_path;
    }
    static const std::vector<std::pair<std::wstring, std::wstring>> kDriveMap = []() {
        std::vector<std::pair<std::wstring, std::wstring>> m;
        wchar_t drives[128]{};
        DWORD len = ::GetLogicalDriveStringsW(127, drives);
        for (DWORD i = 0; i < len;) {
            std::wstring root(drives + i);
            i += static_cast<DWORD>(root.size()) + 1;
            if (root.size() >= 2) {
                std::wstring letter = root.substr(0, 2); // e.g. "C:"
                wchar_t target[512]{};
                if (::QueryDosDeviceW(letter.c_str(), target, 512) > 0) {
                    std::wstring dev(target);
                    for (wchar_t& c : dev) {
                        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
                    }
                    m.emplace_back(std::move(dev), std::move(letter));
                }
            }
        }
        return m;
    }();

    std::wstring lower_nt = nt_path;
    for (wchar_t& c : lower_nt) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    for (const auto& [dev, letter] : kDriveMap) {
        if (lower_nt.size() > dev.size() &&
            lower_nt.compare(0, dev.size(), dev) == 0 &&
            lower_nt[dev.size()] == L'\\') {
            return letter + nt_path.substr(dev.size());
        }
    }
    if (lower_nt.rfind(L"\\systemroot\\", 0) == 0) {
        wchar_t win_dir[MAX_PATH]{};
        if (::GetWindowsDirectoryW(win_dir, MAX_PATH) > 0) {
            return std::wstring(win_dir) + nt_path.substr(11);
        }
    }
    return {};
}

AppHistoryEntry* resolve_srum_entry(
    std::unordered_map<std::string, AppHistoryEntry>& entries,
    const std::string& raw_app_id,
    uint8_t id_type) {
    if (raw_app_id.empty()) return nullptr;

    if (id_type == 0) {
        // Win32 binary path or kernel name (e.g. \Device\HarddiskVolume3\...\svchost.exe [netsvcs])
        std::string trimmed = raw_app_id;
        while (!trimmed.empty() && (trimmed.front() == '!' || trimmed.front() == ' ')) {
            trimmed.erase(trimmed.begin());
        }
        // Strip service host group suffix like " [netsvcs]" so all svchost instances aggregate together
        if (size_t sp_br = trimmed.find(" ["); sp_br != std::string::npos) {
            trimmed.resize(sp_br);
        }
        while (!trimmed.empty() && trimmed.back() == ' ') {
            trimmed.pop_back();
        }
        if (trimmed.empty()) return nullptr;

        // Check whether a full device/drive path still exists on disk; deleted/old versions roll into "卸载的进程"
        std::wstring dos_path = nt_device_path_to_dos_path(win::utf8_to_wide(trimmed));
        const bool is_full_path = !dos_path.empty() ||
                                  (trimmed.find('\\') != std::string::npos && trimmed.rfind("\\Device\\", 0) == 0);
        if (is_full_path) {
            if (dos_path.empty() || !file_exists_w(dos_path)) {
                auto& uninst = entries["win32:__uninstalled__"];
                if (uninst.package_family_name.empty()) {
                    uninst.package_family_name = "win32:__uninstalled__";
                    uninst.app_name = "卸载的进程";
                    uninst.is_packaged = false;
                }
                return &uninst;
            }
        }

        std::string exe = win::extract_filename(trimmed);
        if (exe.empty()) return nullptr;
        std::string lower_exe = win::to_lower_ascii(exe);
        std::string disp_name = exe;
        if (lower_exe == "system interrupts") disp_name = "系统中断";
        else if (lower_exe == "system") disp_name = "系统";

        std::string key = "win32:" + lower_exe;
        auto& ent = entries[key];
        if (ent.package_family_name.empty()) {
            ent.package_family_name = key;
            ent.app_name = disp_name;
            ent.is_packaged = false;
        }
        if (ent.icon_path.empty() && !dos_path.empty()) {
            ent.icon_path = win::wide_to_utf8(dos_path);
        }
        return &ent;
    }

    if (id_type == 1) {
        // SRUM IdType=1 represents Windows services hosted by svchost.exe (e.g. DoSvc, BITS, wuauserv)
        auto& svchost = entries["win32:svchost.exe"];
        if (svchost.package_family_name.empty()) {
            svchost.package_family_name = "win32:svchost.exe";
            svchost.app_name = "svchost.exe";
            svchost.is_packaged = false;
        }
        return &svchost;
    }

    std::string candidate = raw_app_id;
    size_t bang = candidate.find('!');
    if (bang != std::string::npos) {
        candidate = candidate.substr(0, bang);
    }
    std::string base = extract_package_base_name(candidate);
    if (base.empty()) return nullptr;
    auto it = entries.find(base);
    if (it != entries.end()) {
        return &it->second;
    }
    if (id_type == 2) {
        auto& ent = entries[base];
        ent.package_family_name = base;
        ent.app_name = base;
        ent.is_packaged = true;
        return &ent;
    }
    return nullptr;
}

bool shared_copy_file(const std::wstring& src, const std::wstring& dst, DWORD* out_err = nullptr) {
    win::UniqueHandle h_src;
    DWORD last_err = 0;
    for (int attempt = 0; attempt < 4; ++attempt) {
        h_src.reset(::CreateFileW(
            src.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr));
        if (h_src) break;
        last_err = ::GetLastError();
        if (last_err != ERROR_SHARING_VIOLATION) break;
        ::Sleep(150);
    }
    if (!h_src) {
        if (out_err) *out_err = last_err;
        return false;
    }
    win::UniqueHandle h_dst(::CreateFileW(
        dst.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h_dst) {
        if (out_err) *out_err = ::GetLastError();
        return false;
    }
    std::vector<uint8_t> buf(256 * 1024);
    for (;;) {
        DWORD rd = 0;
        if (!::ReadFile(h_src.get(), buf.data(), static_cast<DWORD>(buf.size()), &rd, nullptr)) {
            if (out_err) *out_err = ::GetLastError();
            return false;
        }
        if (rd == 0) break;
        DWORD wr = 0;
        if (!::WriteFile(h_dst.get(), buf.data(), rd, &wr, nullptr) || wr != rd) {
            if (out_err) *out_err = ::GetLastError();
            return false;
        }
    }
    return true;
}

bool run_hidden_process(const std::wstring& cmd_line, DWORD timeout_ms = 20000) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring mutable_cmd = cmd_line;
    if (!::CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    win::UniqueHandle h_proc(pi.hProcess);
    win::UniqueHandle h_thr(pi.hThread);
    if (::WaitForSingleObject(h_proc.get(), timeout_ms) != WAIT_OBJECT_0) {
        ::TerminateProcess(h_proc.get(), 1);
        return false;
    }
    DWORD exit_code = 1;
    ::GetExitCodeProcess(h_proc.get(), &exit_code);
    return exit_code == 0;
}

bool vss_copy_srudb(const std::wstring& src_db, const std::wstring& dst_db) {
    wchar_t win_dir[MAX_PATH]{};
    if (::GetWindowsDirectoryW(win_dir, MAX_PATH) == 0) return false;
    std::wstring esentutl = std::wstring(win_dir) + L"\\System32\\esentutl.exe";
    if (!file_exists_w(esentutl)) return false;
    std::wstring cmd = L"\"" + esentutl + L"\" /y \"" + src_db + L"\" /d \"" + dst_db + L"\" /vss";
    return run_hidden_process(cmd, 25000) && file_exists_w(dst_db);
}

bool repair_temp_srudb(const std::wstring& dst_db) {
    wchar_t win_dir[MAX_PATH]{};
    if (::GetWindowsDirectoryW(win_dir, MAX_PATH) == 0) return false;
    std::wstring esentutl = std::wstring(win_dir) + L"\\System32\\esentutl.exe";
    if (!file_exists_w(esentutl)) return false;
    std::wstring cmd = L"\"" + esentutl + L"\" /p \"" + dst_db + L"\" /o";
    return run_hidden_process(cmd, 25000);
}

void cleanup_temp_dir(const std::wstring& dir) {
    std::wstring glob = dir + L"*";
    WIN32_FIND_DATAW fd{};
    HANDLE hf = ::FindFirstFileW(glob.c_str(), &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
                continue;
            }
            ::DeleteFileW((dir + fd.cFileName).c_str());
        } while (::FindNextFileW(hf, &fd));
        ::FindClose(hf);
    }
    ::RemoveDirectoryW(dir.c_str());
}

// Optional native ESENT reader for Windows SRUDB.dat (works when accessible/elevated).
// Copies SRUDB.dat + SRU*.log + SRU.chk with full share flags into a private temp folder,
// runs ESE soft recovery so dirty-shutdown logs replay cleanly, then reads App & Network tables.
bool try_seed_from_srudb(std::unordered_map<std::string, AppHistoryEntry>& entries, std::string& status_out) {
    wchar_t win_dir[MAX_PATH]{};
    if (::GetWindowsDirectoryW(win_dir, MAX_PATH) == 0) return false;
    std::wstring src_dir = std::wstring(win_dir) + L"\\System32\\sru\\";
    std::wstring src_db = src_dir + L"SRUDB.dat";

    wchar_t tmp_base[MAX_PATH]{};
    if (::GetTempPathW(MAX_PATH, tmp_base) == 0) return false;
    wchar_t sub[64]{};
    std::swprintf(sub, 64, L"ktm_sru_%lu\\", ::GetCurrentProcessId());
    std::wstring tmp_dir = std::wstring(tmp_base) + sub;
    ::CreateDirectoryW(tmp_dir.c_str(), nullptr);

    std::wstring dst_db = tmp_dir + L"SRUDB.dat";
    DWORD copy_err = 0;
    bool used_vss = false;
    if (!shared_copy_file(src_db, dst_db, &copy_err)) {
        if (copy_err == ERROR_SHARING_VIOLATION && vss_copy_srudb(src_db, dst_db)) {
            used_vss = true;
        } else {
            cleanup_temp_dir(tmp_dir);
            if (copy_err == ERROR_ACCESS_DENIED) {
                status_out = "需要管理员权限读取 SRUDB.dat";
            } else if (copy_err == ERROR_SHARING_VIOLATION) {
                status_out = "SRUDB.dat 正被系统服务独占占用，当前显示实时会话累计";
            } else {
                status_out = "无法读取 SRUDB.dat (Win32=" + std::to_string(copy_err) + ")";
            }
            return false;
        }
    }

    if (used_vss) {
        // VSS copy captures SRUDB.dat in dirty-shutdown state; repair our private temp copy cleanly
        repair_temp_srudb(dst_db);
    } else {
        // Copy SRU*.log and SRU.chk for ESE soft-recovery replay
        shared_copy_file(src_dir + L"SRU.chk", tmp_dir + L"SRU.chk");
        WIN32_FIND_DATAW fd{};
        HANDLE hf = ::FindFirstFileW((src_dir + L"SRU*.log").c_str(), &fd);
        if (hf != INVALID_HANDLE_VALUE) {
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    shared_copy_file(src_dir + fd.cFileName, tmp_dir + fd.cFileName);
                }
            } while (::FindNextFileW(hf, &fd));
            ::FindClose(hf);
        }
    }

    HMODULE esent = ::LoadLibraryW(L"esent.dll");
    if (!esent) {
        cleanup_temp_dir(tmp_dir);
        status_out = "esent.dll 加载失败";
        return false;
    }

    auto fn_create_inst = reinterpret_cast<decltype(&::JetCreateInstanceW)>(
        ::GetProcAddress(esent, "JetCreateInstanceW"));
    auto fn_set_param = reinterpret_cast<decltype(&::JetSetSystemParameterW)>(
        ::GetProcAddress(esent, "JetSetSystemParameterW"));
    auto fn_init = reinterpret_cast<decltype(&::JetInit)>(
        ::GetProcAddress(esent, "JetInit"));
    auto fn_term = reinterpret_cast<decltype(&::JetTerm)>(
        ::GetProcAddress(esent, "JetTerm"));
    auto fn_begin_sess = reinterpret_cast<decltype(&::JetBeginSessionW)>(
        ::GetProcAddress(esent, "JetBeginSessionW"));
    auto fn_end_sess = reinterpret_cast<decltype(&::JetEndSession)>(
        ::GetProcAddress(esent, "JetEndSession"));
    auto fn_attach_db = reinterpret_cast<decltype(&::JetAttachDatabaseW)>(
        ::GetProcAddress(esent, "JetAttachDatabaseW"));
    auto fn_open_db = reinterpret_cast<decltype(&::JetOpenDatabaseW)>(
        ::GetProcAddress(esent, "JetOpenDatabaseW"));
    auto fn_open_table = reinterpret_cast<decltype(&::JetOpenTableW)>(
        ::GetProcAddress(esent, "JetOpenTableW"));
    auto fn_close_table = reinterpret_cast<decltype(&::JetCloseTable)>(
        ::GetProcAddress(esent, "JetCloseTable"));
    auto fn_get_col_info = reinterpret_cast<decltype(&::JetGetColumnInfoW)>(
        ::GetProcAddress(esent, "JetGetColumnInfoW"));
    auto fn_move = reinterpret_cast<decltype(&::JetMove)>(
        ::GetProcAddress(esent, "JetMove"));
    auto fn_ret_col = reinterpret_cast<decltype(&::JetRetrieveColumn)>(
        ::GetProcAddress(esent, "JetRetrieveColumn"));

    if (!fn_create_inst || !fn_set_param || !fn_init || !fn_term || !fn_begin_sess || !fn_end_sess ||
        !fn_attach_db || !fn_open_db || !fn_open_table || !fn_close_table || !fn_get_col_info ||
        !fn_move || !fn_ret_col) {
        ::FreeLibrary(esent);
        cleanup_temp_dir(tmp_dir);
        return false;
    }

    bool any_table_read = false;
    const uint64_t cycles_per_ms = query_cpu_cycles_per_ms();

    JET_INSTANCE inst = 0;
    JET_ERR err = fn_create_inst(&inst, L"KtmSrumInst");
    if (err == JET_errSuccess) {
        fn_set_param(&inst, 0, JET_paramSystemPath, 0, tmp_dir.c_str());
        fn_set_param(&inst, 0, JET_paramTempPath, 0, tmp_dir.c_str());
        fn_set_param(&inst, 0, JET_paramLogFilePath, 0, tmp_dir.c_str());
        fn_set_param(&inst, 0, JET_paramAlternateDatabaseRecoveryPath, 0, tmp_dir.c_str());
        fn_set_param(&inst, 0, JET_paramBaseName, 0, L"SRU");
        fn_set_param(&inst, 0, JET_paramRecovery, 0, L"On");
        fn_set_param(&inst, 0, JET_paramDeleteOutOfRangeLogs, 1, nullptr);
        fn_set_param(&inst, 0, JET_paramNoInformationEvent, 1, nullptr);
        fn_set_param(&inst, 0, JET_paramEnableIndexChecking, 0, nullptr);
        err = fn_init(&inst);
        if (err == JET_errSuccess) {
            JET_SESID ses = 0;
            err = fn_begin_sess(inst, &ses, nullptr, nullptr);
            if (err == JET_errSuccess) {
                err = fn_attach_db(ses, dst_db.c_str(), 0);
                if (err == JET_errSuccess) {
                    JET_DBID db = 0;
                    err = fn_open_db(ses, dst_db.c_str(), nullptr, &db, 0);
                    if (err == JET_errSuccess) {
                        // Step 1: Load SruDbIdMapTable (IdIndex -> UTF-16 AppId blob + IdType)
                        struct SrumIdInfo {
                            std::string name;
                            uint8_t id_type = 0;
                        };
                        std::unordered_map<int32_t, SrumIdInfo> id_to_app;
                        JET_TABLEID tbl_map = 0;
                        if (fn_open_table(ses, db, L"SruDbIdMapTable", nullptr, 0, JET_bitDbReadOnly, &tbl_map) == JET_errSuccess) {
                            JET_COLUMNDEF col_id{}, col_type{}, col_blob{};
                            col_id.cbStruct = col_type.cbStruct = col_blob.cbStruct = sizeof(JET_COLUMNDEF);
                            if (fn_get_col_info(ses, db, L"SruDbIdMapTable", L"IdIndex", &col_id, sizeof(col_id), JET_ColInfo) == JET_errSuccess &&
                                fn_get_col_info(ses, db, L"SruDbIdMapTable", L"IdBlob", &col_blob, sizeof(col_blob), JET_ColInfo) == JET_errSuccess) {
                                fn_get_col_info(ses, db, L"SruDbIdMapTable", L"IdType", &col_type, sizeof(col_type), JET_ColInfo);
                                JET_ERR mv = fn_move(ses, tbl_map, JET_MoveFirst, 0);
                                while (mv == JET_errSuccess) {
                                    int32_t id_val = 0;
                                    uint8_t id_type = 0;
                                    wchar_t blob_w[512]{};
                                    unsigned long actual_id = 0, actual_tp = 0, actual_blob = 0;
                                    fn_ret_col(ses, tbl_map, col_id.columnid, &id_val, sizeof(id_val), &actual_id, 0, nullptr);
                                    if (col_type.columnid != 0) {
                                        fn_ret_col(ses, tbl_map, col_type.columnid, &id_type, sizeof(id_type), &actual_tp, 0, nullptr);
                                    }
                                    if (id_type <= 2 &&
                                        fn_ret_col(ses, tbl_map, col_blob.columnid, blob_w, sizeof(blob_w) - 2, &actual_blob, 0, nullptr) >= 0 &&
                                        actual_blob >= 2) {
                                        std::string utf8 = win::wide_to_utf8(blob_w, static_cast<int>(actual_blob / sizeof(wchar_t)));
                                        while (!utf8.empty() && utf8.back() == '\0') utf8.pop_back();
                                        if (!utf8.empty()) {
                                            id_to_app[id_val] = SrumIdInfo{std::move(utf8), id_type};
                                        }
                                    }
                                    mv = fn_move(ses, tbl_map, JET_MoveNext, 0);
                                }
                            }
                            fn_close_table(ses, tbl_map);
                        }

                        // Helper to find SRUM table column
                        auto query_col = [&](const wchar_t* tbl, const wchar_t* col, JET_COLUMNID& cid) -> bool {
                            JET_COLUMNDEF cd{};
                            cd.cbStruct = sizeof(cd);
                            if (fn_get_col_info(ses, db, tbl, col, &cd, sizeof(cd), JET_ColInfo) == JET_errSuccess) {
                                cid = cd.columnid;
                                return true;
                            }
                            return false;
                        };

                        // Step 2: {D10CA2FE-6FCF-4F6D-848E-B2E99266FA89} App Resource Usage (CPU cycles)
                        const wchar_t* kAppResTbl = L"{D10CA2FE-6FCF-4F6D-848E-B2E99266FA89}";
                        JET_TABLEID tbl_app = 0;
                        if (fn_open_table(ses, db, kAppResTbl, nullptr, 0, JET_bitDbReadOnly, &tbl_app) == JET_errSuccess) {
                            any_table_read = true;
                            JET_COLUMNID c_appid = 0, c_fg = 0, c_bg = 0;
                            if (query_col(kAppResTbl, L"AppId", c_appid) &&
                                (query_col(kAppResTbl, L"ForegroundCycleTime", c_fg) ||
                                 query_col(kAppResTbl, L"BackgroundCycleTime", c_bg))) {
                                query_col(kAppResTbl, L"BackgroundCycleTime", c_bg);
                                JET_ERR mv = fn_move(ses, tbl_app, JET_MoveFirst, 0);
                                while (mv == JET_errSuccess) {
                                    int32_t app_id = 0;
                                    uint64_t fg = 0, bg = 0;
                                    unsigned long a0 = 0, a1 = 0, a2 = 0;
                                    if (fn_ret_col(ses, tbl_app, c_appid, &app_id, sizeof(app_id), &a0, 0, nullptr) >= 0) {
                                        auto it = id_to_app.find(app_id);
                                        if (it != id_to_app.end()) {
                                            if (auto* ent = resolve_srum_entry(entries, it->second.name, it->second.id_type)) {
                                                if (c_fg) fn_ret_col(ses, tbl_app, c_fg, &fg, sizeof(fg), &a1, 0, nullptr);
                                                if (c_bg) fn_ret_col(ses, tbl_app, c_bg, &bg, sizeof(bg), &a2, 0, nullptr);
                                                ent->cpu_time_ms += (fg + bg) / cycles_per_ms;
                                            }
                                        }
                                    }
                                    mv = fn_move(ses, tbl_app, JET_MoveNext, 0);
                                }
                            }
                            fn_close_table(ses, tbl_app);
                        }

                        // Step 3: {973F5D5C-1D90-4944-BE8E-24B94231A174} Network Data Usage
                        const wchar_t* kNetTbl = L"{973F5D5C-1D90-4944-BE8E-24B94231A174}";
                        JET_TABLEID tbl_net = 0;
                        if (fn_open_table(ses, db, kNetTbl, nullptr, 0, JET_bitDbReadOnly, &tbl_net) == JET_errSuccess) {
                            any_table_read = true;
                            JET_COLUMNID c_appid = 0, c_sent = 0, c_recvd = 0;
                            if (query_col(kNetTbl, L"AppId", c_appid) &&
                                (query_col(kNetTbl, L"BytesSent", c_sent) ||
                                 query_col(kNetTbl, L"BytesRecvd", c_recvd))) {
                                query_col(kNetTbl, L"BytesRecvd", c_recvd);
                                JET_ERR mv = fn_move(ses, tbl_net, JET_MoveFirst, 0);
                                while (mv == JET_errSuccess) {
                                    int32_t app_id = 0;
                                    uint64_t snt = 0, rcv = 0;
                                    unsigned long a0 = 0, a1 = 0, a2 = 0;
                                    if (fn_ret_col(ses, tbl_net, c_appid, &app_id, sizeof(app_id), &a0, 0, nullptr) >= 0) {
                                        auto it = id_to_app.find(app_id);
                                        if (it != id_to_app.end()) {
                                            if (auto* ent = resolve_srum_entry(entries, it->second.name, it->second.id_type)) {
                                                if (c_sent) fn_ret_col(ses, tbl_net, c_sent, &snt, sizeof(snt), &a1, 0, nullptr);
                                                if (c_recvd) fn_ret_col(ses, tbl_net, c_recvd, &rcv, sizeof(rcv), &a2, 0, nullptr);
                                                ent->network_bytes += (snt + rcv);
                                            }
                                        }
                                    }
                                    mv = fn_move(ses, tbl_net, JET_MoveNext, 0);
                                }
                            }
                            fn_close_table(ses, tbl_net);
                        }
                    }
                }
                fn_end_sess(ses, 0);
            }
            fn_term(inst);
        }
    }
    ::FreeLibrary(esent);
    cleanup_temp_dir(tmp_dir);
    if (!any_table_read && status_out.empty()) {
        status_out = "SRUM 数据库打开失败 (JET_ERR=" + std::to_string(err) + ")";
    }
    return any_table_read;
}

} // namespace

AppHistoryCollector::AppHistoryCollector() = default;

void AppHistoryCollector::scan_installed_packages() {
    if (scanned_) {
        return;
    }
    scanned_ = true;

    win::UniqueRegKey root;
    const wchar_t* kPath =
        L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages";
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, kPath, 0, KEY_READ, root.put()) != ERROR_SUCCESS) {
        return;
    }

    DWORD idx = 0;
    wchar_t subkey_name[256]{};
    DWORD name_len = 256;
    while (::RegEnumKeyExW(root.get(), idx++, subkey_name, &name_len, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
        std::wstring full_w(subkey_name, name_len);
        std::string full_name = win::wide_to_utf8(full_w);
        name_len = 256;

        std::string base = extract_package_base_name(full_name);
        if (base.empty()) {
            continue;
        }

        win::UniqueRegKey pkg_key;
        if (::RegOpenKeyExW(root.get(), subkey_name, 0, KEY_READ, pkg_key.put()) != ERROR_SUCCESS) {
            continue;
        }

        wchar_t val[512]{};
        DWORD val_bytes = sizeof(val);
        DWORD type = 0;
        std::wstring root_dir;
        if (::RegQueryValueExW(pkg_key.get(), L"PackageRootFolder", nullptr, &type,
                               reinterpret_cast<LPBYTE>(val), &val_bytes) == ERROR_SUCCESS &&
            type == REG_SZ) {
            root_dir = val;
        }

        ManifestMeta meta;
        if (!root_dir.empty()) {
            meta = parse_appx_manifest(root_dir, full_w);
        }

        // Match Task Manager: skip headless UWP framework/resource packages (e.g., VCLibs, Xaml)
        if (meta.is_framework || (!root_dir.empty() && !meta.has_applications)) {
            continue;
        }

        auto& entry = entries_[base];
        entry.is_packaged = true;
        if (entry.package_family_name.empty()) {
            entry.package_family_name = base;
            entry.app_name = base;
        }

        val_bytes = sizeof(val);
        if (::RegQueryValueExW(pkg_key.get(), L"DisplayName", nullptr, &type,
                               reinterpret_cast<LPBYTE>(val), &val_bytes) == ERROR_SUCCESS &&
            type == REG_SZ) {
            std::string resolved = resolve_indirect_string(val);
            if (!resolved.empty()) {
                entry.app_name = resolved;
            } else {
                std::string disp = win::wide_to_utf8(val);
                if (!disp.empty() && disp[0] != '@' && disp.rfind("ms-resource:", 0) != 0) {
                    entry.app_name = disp;
                }
            }
        }
        if ((entry.app_name.empty() || entry.app_name == base) && !meta.display_name.empty()) {
            entry.app_name = meta.display_name;
        }
        if (entry.publisher.empty() && !meta.publisher_display_name.empty()) {
            entry.publisher = meta.publisher_display_name;
        }

        if (entry.icon_path.empty() && !root_dir.empty()) {
            std::wstring logo_path = find_best_uwp_logo(root_dir, meta.logo_rel);
            if (!logo_path.empty()) {
                entry.icon_path = win::wide_to_utf8(logo_path);
            } else {
                std::wstring pattern = root_dir + L"\\*.exe";
                WIN32_FIND_DATAW fd{};
                HANDLE hf = ::FindFirstFileW(pattern.c_str(), &fd);
                if (hf != INVALID_HANDLE_VALUE) {
                    entry.icon_path = win::wide_to_utf8(root_dir + L"\\" + fd.cFileName);
                    ::FindClose(hf);
                }
            }
        }
    }

    srum_loaded_ = try_seed_from_srudb(entries_, srum_status_);
}

void AppHistoryCollector::collect(
    const std::vector<ProcessInfo>& processes,
    double sample_interval_sec,
    std::vector<AppHistoryEntry>& out_history) {
    scan_installed_packages();

    std::unordered_map<uint32_t, uint64_t> next_pid_cpu;
    for (const auto& p : processes) {
        if (p.pid == 0 || p.pid == 4) continue;
        next_pid_cpu[p.pid] = p.cpu_time_100ns;

        std::string key;
        bool is_pkg = false;
        if (!p.package_full_name.empty()) {
            key = extract_package_base_name(p.package_full_name);
            is_pkg = true;
        } else if (!p.image_path.empty()) {
            std::string lp = win::to_lower_ascii(p.image_path);
            if (lp.find("\\windowsapps\\") != std::string::npos ||
                lp.find("\\systemapps\\") != std::string::npos) {
                key = p.name;
                is_pkg = true;
            } else {
                key = "win32:" + win::to_lower_ascii(p.name);
            }
        } else if (!p.name.empty()) {
            key = "win32:" + win::to_lower_ascii(p.name);
        }
        if (key.empty()) {
            continue;
        }

        auto& entry = entries_[key];
        if (entry.package_family_name.empty()) {
            entry.package_family_name = key;
            entry.is_packaged = is_pkg;
            entry.app_name = is_pkg
                                 ? (!p.display_name.empty() ? p.display_name : (!p.name.empty() ? p.name : key))
                                 : (!p.name.empty() ? p.name : key);
        } else if (is_pkg && !p.display_name.empty() &&
                   (entry.app_name == entry.package_family_name || entry.app_name == p.name)) {
            entry.app_name = p.display_name;
        }
        if (entry.publisher.empty() && !p.publisher.empty()) {
            entry.publisher = p.publisher;
        }
        if (entry.icon_path.empty() && !p.image_path.empty()) {
            entry.icon_path = p.image_path;
        }

        auto prev_it = prev_pid_cpu_100ns_.find(p.pid);
        if (prev_it == prev_pid_cpu_100ns_.end()) {
            if (!srum_loaded_) {
                entry.cpu_time_ms += p.cpu_time_100ns / 10000ULL;
            }
        } else if (p.cpu_time_100ns >= prev_it->second) {
            uint64_t delta_100ns = p.cpu_time_100ns - prev_it->second;
            entry.cpu_time_ms += delta_100ns / 10000ULL;
        }
        if (sample_interval_sec > 0.0 && p.network_bytes_per_sec > 0.0) {
            entry.network_bytes += static_cast<uint64_t>(p.network_bytes_per_sec * sample_interval_sec);
        }
    }
    prev_pid_cpu_100ns_ = std::move(next_pid_cpu);

    out_history.clear();
    out_history.reserve(entries_.size());
    for (const auto& [k, v] : entries_) {
        out_history.push_back(v);
    }
    std::sort(out_history.begin(), out_history.end(),
              [](const AppHistoryEntry& a, const AppHistoryEntry& b) {
                  if (a.cpu_time_ms != b.cpu_time_ms) return a.cpu_time_ms > b.cpu_time_ms;
                  return a.app_name < b.app_name;
              });
}

void AppHistoryCollector::reset_history() {
    for (auto& [k, v] : entries_) {
        v.cpu_time_ms = 0;
        v.network_bytes = 0;
        v.metered_network_bytes = 0;
        v.tile_updates_bytes = 0;
    }
    prev_pid_cpu_100ns_.clear();
}

} // namespace ktm
