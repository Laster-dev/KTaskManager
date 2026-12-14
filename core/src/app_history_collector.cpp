#include "ktm/app_history_collector.hpp"
#include "ktm/i18n.hpp"
#include "ktm/win_utils.hpp"

#include <Windows.h>
#include <objbase.h>
#include <powrprof.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_set>

namespace ktm {

namespace {

constexpr uint64_t kOleEpochFileTime = 94353120000000000ULL; // 1899-12-30 00:00:00 UTC

uint64_t current_utc_filetime() noexcept {
    FILETIME ft{};
    ::GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli{};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    return uli.QuadPart;
}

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

std::wstring to_lower_w(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return out;
}

// Fast single-glob UWP logo resolver (1-2 syscalls instead of 11+ sequential probes)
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

    const size_t slash = stem.find_last_of(L'\\');
    const std::wstring dir = (slash == std::wstring::npos) ? root_dir : stem.substr(0, slash);
    const std::wstring base_stem_lower = to_lower_w((slash == std::wstring::npos) ? stem : stem.substr(slash + 1));
    const std::wstring ext_lower = to_lower_w(ext);

    std::wstring glob = stem + L"*" + ext;
    WIN32_FIND_DATAW fd{};
    HANDLE hf = ::FindFirstFileW(glob.c_str(), &fd);
    if (hf == INVALID_HANDLE_VALUE) return {};

    static constexpr const wchar_t* kPreferredSuffixes[] = {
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

    int best_rank = 999;
    std::wstring best_file;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        std::wstring fname(fd.cFileName);
        std::wstring fl = to_lower_w(fname);
        int rank = 100;
        if (fl.size() > base_stem_lower.size() + ext_lower.size() &&
            fl.compare(0, base_stem_lower.size(), base_stem_lower) == 0 &&
            fl.compare(fl.size() - ext_lower.size(), ext_lower.size(), ext_lower) == 0) {
            std::wstring suf = fl.substr(base_stem_lower.size(), fl.size() - base_stem_lower.size() - ext_lower.size());
            for (int i = 0; i < static_cast<int>(_countof(kPreferredSuffixes)); ++i) {
                if (suf == kPreferredSuffixes[i]) {
                    rank = i;
                    break;
                }
            }
        }
        if (rank < best_rank) {
            best_rank = rank;
            best_file = dir + L"\\" + fname;
            if (best_rank == 0) break;
        }
    } while (::FindNextFileW(hf, &fd));
    ::FindClose(hf);
    return best_file;
}

struct ManifestMeta {
    bool has_applications = false;
    bool is_framework = false;
    std::string display_name;
    std::string publisher_display_name;
    std::string logo_rel;
};

ManifestMeta parse_appx_manifest(const std::wstring& root_dir, const std::wstring& full_name, bool need_display_name) {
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

    // Fast reject framework / headless packages BEFORE doing any SHLoadIndirectString work
    const std::string fw = extract_xml_tag(xml, "Framework");
    if (fw == "true" || fw == "True") {
        meta.is_framework = true;
        return meta;
    }
    meta.has_applications = (xml.find("<Applications") != std::string::npos &&
                             xml.find("<Application ") != std::string::npos);
    if (!meta.has_applications) {
        return meta;
    }

    if (need_display_name) {
        std::string disp = extract_xml_attr(xml, "<uap:VisualElements", "DisplayName");
        if (disp.empty()) disp = extract_xml_tag(xml, "DisplayName");
        meta.display_name = resolve_manifest_indirect(full_name, disp);
    }

    // Only keep literal PublisherDisplayName (avoid expensive PRI/SHLoadIndirectString calls for unused publisher column)
    std::string pub = extract_xml_tag(xml, "PublisherDisplayName");
    if (!pub.empty() && pub[0] != '@' && pub.rfind("ms-resource:", 0) != 0) {
        meta.publisher_display_name = std::move(pub);
    }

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
                std::wstring letter = root.substr(0, 2);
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

AppHistoryEntry* resolve_srum_id_once(
    std::unordered_map<std::string, AppHistoryEntry>& entries,
    std::unordered_map<std::wstring, bool>& exists_cache,
    const std::string& raw_app_id,
    uint8_t id_type) {
    if (id_type == 1) {
        auto& svchost = entries["win32:svchost.exe"];
        if (svchost.package_family_name.empty()) {
            svchost.package_family_name = "win32:svchost.exe";
            svchost.app_name = "svchost.exe";
            svchost.is_packaged = false;
        }
        return &svchost;
    }

    if (raw_app_id.empty()) return nullptr;

    if (id_type == 0) {
        std::string trimmed = raw_app_id;
        while (!trimmed.empty() && (trimmed.front() == '!' || trimmed.front() == ' ')) {
            trimmed.erase(trimmed.begin());
        }
        if (size_t sp_br = trimmed.find(" ["); sp_br != std::string::npos) {
            trimmed.resize(sp_br);
        }
        while (!trimmed.empty() && trimmed.back() == ' ') {
            trimmed.pop_back();
        }
        if (trimmed.empty()) return nullptr;

        std::wstring dos_path = nt_device_path_to_dos_path(win::utf8_to_wide(trimmed));
        const bool is_full_path = !dos_path.empty() ||
                                  (trimmed.find('\\') != std::string::npos && trimmed.rfind("\\Device\\", 0) == 0);
        if (is_full_path) {
            bool exists = false;
            if (!dos_path.empty()) {
                auto [it, inserted] = exists_cache.emplace(dos_path, false);
                if (inserted) {
                    it->second = file_exists_w(dos_path);
                }
                exists = it->second;
            }
            if (!exists) {
                auto& uninst = entries["win32:__uninstalled__"];
                if (uninst.package_family_name.empty()) {
                    uninst.package_family_name = "win32:__uninstalled__";
                    uninst.app_name = KTMT("Uninstalled processes");
                    uninst.is_packaged = false;
                }
                return &uninst;
            }
        }

        std::string exe = win::extract_filename(trimmed);
        if (exe.empty()) return nullptr;
        std::string lower_exe = win::to_lower_ascii(exe);
        std::string disp_name = exe;
        if (lower_exe == "system interrupts") disp_name = KTMT("System interrupts");
        else if (lower_exe == "system") disp_name = KTMT("System");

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

    if (id_type == 2) {
        std::string candidate = raw_app_id;
        size_t bang = candidate.find('!');
        if (bang != std::string::npos) {
            candidate.resize(bang);
        }
        std::string base = extract_package_base_name(candidate);
        if (base.empty()) return nullptr;
        auto& ent = entries[base];
        if (ent.package_family_name.empty()) {
            ent.package_family_name = base;
            ent.app_name = base;
            ent.is_packaged = true;
        }
        return &ent;
    }

    return nullptr;
}

void scan_installed_packages_into(std::unordered_map<std::string, AppHistoryEntry>& out_entries) {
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

        // Skip duplicate package versions if we already have full metadata
        if (auto existing = out_entries.find(base);
            existing != out_entries.end() &&
            !existing->second.icon_path.empty() &&
            existing->second.app_name != base) {
            continue;
        }

        win::UniqueRegKey pkg_key;
        if (::RegOpenKeyExW(root.get(), subkey_name, 0, KEY_READ, pkg_key.put()) != ERROR_SUCCESS) {
            continue;
        }

        wchar_t val[512]{};
        DWORD val_bytes = sizeof(val) - sizeof(wchar_t);
        DWORD type = 0;
        std::wstring root_dir;
        if (::RegQueryValueExW(pkg_key.get(), L"PackageRootFolder", nullptr, &type,
                               reinterpret_cast<LPBYTE>(val), &val_bytes) == ERROR_SUCCESS &&
            type == REG_SZ) {
            val[val_bytes / sizeof(wchar_t)] = L'\0';
            root_dir = val;
        }

        // Check registry DisplayName first so manifest parsing can skip SHLoadIndirectString when already resolved
        std::string reg_disp_name;
        val_bytes = sizeof(val) - sizeof(wchar_t);
        if (::RegQueryValueExW(pkg_key.get(), L"DisplayName", nullptr, &type,
                               reinterpret_cast<LPBYTE>(val), &val_bytes) == ERROR_SUCCESS &&
            type == REG_SZ) {
            val[val_bytes / sizeof(wchar_t)] = L'\0';
            std::string resolved = resolve_indirect_string(val);
            if (!resolved.empty()) {
                reg_disp_name = std::move(resolved);
            } else {
                std::string disp = win::wide_to_utf8(val);
                if (!disp.empty() && disp[0] != '@' && disp.rfind("ms-resource:", 0) != 0) {
                    reg_disp_name = std::move(disp);
                }
            }
        }

        ManifestMeta meta;
        if (!root_dir.empty()) {
            meta = parse_appx_manifest(root_dir, full_w, reg_disp_name.empty());
        }

        // Match Task Manager: skip headless UWP framework/resource packages (e.g., VCLibs, Xaml)
        if (meta.is_framework || (!root_dir.empty() && !meta.has_applications)) {
            continue;
        }

        auto& entry = out_entries[base];
        entry.is_packaged = true;
        if (entry.package_family_name.empty()) {
            entry.package_family_name = base;
            entry.app_name = base;
        }

        if (!reg_disp_name.empty()) {
            entry.app_name = std::move(reg_disp_name);
        } else if ((entry.app_name.empty() || entry.app_name == base) && !meta.display_name.empty()) {
            entry.app_name = std::move(meta.display_name);
        }
        if (entry.publisher.empty() && !meta.publisher_display_name.empty()) {
            entry.publisher = std::move(meta.publisher_display_name);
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
}

struct SruStatsColumn {
    uint32_t col_id;
    uint32_t col_type;
    uint64_t value;
    uint64_t reserved;
};

struct SruStatsRecord {
    SYSTEMTIME timestamp;
    uint32_t app_id_type;
    uint32_t pad0;
    const wchar_t* app_id;
    uint32_t user_id_size;
    uint32_t pad1;
    const void* user_id;
    uint32_t column_count;
    uint32_t pad2;
    const SruStatsColumn* columns;
};

struct SruStatsRecordSet {
    uint32_t record_count;
    uint32_t pad;
    const SruStatsRecord* records;
};

// Fast native SRUM query via srumapi.dll (same live RPC data source as Windows Task Manager, ~30-60ms).
bool try_seed_from_srum_api(
    const std::unordered_set<std::string>& known_packages,
    uint64_t reset_time_ft,
    std::unordered_map<std::string, AppHistoryEntry>& out_srum_entries,
    std::string& status_out) {
    const HRESULT co_hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool need_uninit = (co_hr == S_OK || co_hr == S_FALSE);

    HMODULE srum = ::LoadLibraryW(L"srumapi.dll");
    if (!srum) {
        if (need_uninit) ::CoUninitialize();
        return false;
    }

    using FnSruQueryStats = DWORD(WINAPI*)(DWORD, const SYSTEMTIME*, const SYSTEMTIME*, DWORD, SruStatsRecordSet**);
    using FnSruFreeRecordSet = void(WINAPI*)(SruStatsRecordSet*);
    using FnSruUpdateStats = DWORD(WINAPI*)(DWORD);

    auto fn_query = reinterpret_cast<FnSruQueryStats>(::GetProcAddress(srum, "SruQueryStats"));
    auto fn_free = reinterpret_cast<FnSruFreeRecordSet>(::GetProcAddress(srum, "SruFreeRecordSet"));
    auto fn_update = reinterpret_cast<FnSruUpdateStats>(::GetProcAddress(srum, "SruUpdateStats"));

    if (!fn_query || !fn_free) {
        ::FreeLibrary(srum);
        if (need_uninit) ::CoUninitialize();
        return false;
    }

    // Flush live in-memory SRUM counters: 0 = NetworkDataUsage, 1 = AppResourceUsage (CPU)
    if (fn_update) {
        fn_update(0);
        fn_update(1);
    }

    SYSTEMTIME st_start{}, st_end{};
    ::GetSystemTime(&st_end);
    if (reset_time_ft > 0) {
        FILETIME ft{};
        ft.dwLowDateTime = static_cast<DWORD>(reset_time_ft & 0xFFFFFFFFULL);
        ft.dwHighDateTime = static_cast<DWORD>(reset_time_ft >> 32);
        ::FileTimeToSystemTime(&ft, &st_start);
    } else {
        // Default window: 30 days back (matches Windows Task Manager retention window)
        FILETIME ft_now{};
        ::SystemTimeToFileTime(&st_end, &ft_now);
        ULARGE_INTEGER uli{};
        uli.LowPart = ft_now.dwLowDateTime;
        uli.HighPart = ft_now.dwHighDateTime;
        constexpr uint64_t k30Days100ns = 30ULL * 86400ULL * 10'000'000ULL;
        if (uli.QuadPart > k30Days100ns) uli.QuadPart -= k30Days100ns;
        ft_now.dwLowDateTime = uli.LowPart;
        ft_now.dwHighDateTime = uli.HighPart;
        ::FileTimeToSystemTime(&ft_now, &st_start);
    }

    const uint64_t cycles_per_ms = query_cpu_cycles_per_ms();
    std::unordered_map<std::wstring, bool> path_exists_cache;
    // Cache resolved AppId strings -> AppHistoryEntry* so repeated records avoid string work
    std::unordered_map<std::wstring, AppHistoryEntry*> app_cache_0;
    std::unordered_map<std::wstring, AppHistoryEntry*> app_cache_2;

    auto resolve_cached = [&](uint32_t id_type, const wchar_t* raw_w) -> AppHistoryEntry* {
        if (id_type == 1) {
            return resolve_srum_id_once(out_srum_entries, path_exists_cache, {}, 1);
        }
        if (!raw_w || !raw_w[0] || id_type > 2) return nullptr;
        auto& cache = (id_type == 0) ? app_cache_0 : app_cache_2;
        std::wstring key_w(raw_w);
        auto it = cache.find(key_w);
        if (it != cache.end()) return it->second;
        std::string utf8 = win::wide_to_utf8(key_w);
        AppHistoryEntry* ent = resolve_srum_id_once(out_srum_entries, path_exists_cache, utf8, static_cast<uint8_t>(id_type));
        cache.emplace(std::move(key_w), ent);
        return ent;
    };

    bool any_ok = false;

    // Provider 1: App Resource Usage (CPU cycles) — Flags=2 returns all users/processes
    SruStatsRecordSet* rs_cpu = nullptr;
    DWORD qr_cpu = fn_query(1, &st_start, &st_end, 2, &rs_cpu);
    if (qr_cpu == 0) {
        any_ok = true;
        if (rs_cpu) {
            if (rs_cpu->records) {
                for (uint32_t i = 0; i < rs_cpu->record_count; ++i) {
                    const auto& rec = rs_cpu->records[i];
                    if (!rec.columns || rec.column_count == 0) continue;
                    if (auto* ent = resolve_cached(rec.app_id_type, rec.app_id)) {
                        uint64_t fg = 0, bg = 0;
                        for (uint32_t c = 0; c < rec.column_count; ++c) {
                            const uint32_t cid = rec.columns[c].col_id;
                            if (cid == 0) fg = rec.columns[c].value;
                            else if (cid == 1) bg = rec.columns[c].value;
                        }
                        ent->cpu_time_ms += (fg + bg) / cycles_per_ms;
                    }
                }
            }
            fn_free(rs_cpu);
        }
    }

    // Provider 0: Network Data Usage (BytesSent + BytesRecvd)
    SruStatsRecordSet* rs_net = nullptr;
    DWORD qr_net = fn_query(0, &st_start, &st_end, 2, &rs_net);
    if (qr_net == 0) {
        any_ok = true;
        if (rs_net) {
            if (rs_net->records) {
                for (uint32_t i = 0; i < rs_net->record_count; ++i) {
                    const auto& rec = rs_net->records[i];
                    if (!rec.columns || rec.column_count == 0) continue;
                    if (auto* ent = resolve_cached(rec.app_id_type, rec.app_id)) {
                        uint64_t snt = 0, rcv = 0;
                        for (uint32_t c = 0; c < rec.column_count; ++c) {
                            const uint32_t cid = rec.columns[c].col_id;
                            if (cid == 3) snt = rec.columns[c].value;
                            else if (cid == 4) rcv = rec.columns[c].value;
                        }
                        ent->network_bytes += (snt + rcv);
                    }
                }
            }
            fn_free(rs_net);
        }
    }

    ::FreeLibrary(srum);
    if (need_uninit) ::CoUninitialize();

    if (any_ok) {
        // Prune zero-usage non-installed SRUM entries
        for (auto it = out_srum_entries.begin(); it != out_srum_entries.end();) {
            const auto& e = it->second;
            if (e.cpu_time_ms == 0 && e.network_bytes == 0 && e.metered_network_bytes == 0 && e.tile_updates_bytes == 0 &&
                known_packages.count(it->first) == 0) {
                it = out_srum_entries.erase(it);
            } else {
                ++it;
            }
        }
        status_out.clear();
        return true;
    }

    if (qr_cpu == ERROR_ACCESS_DENIED || qr_net == ERROR_ACCESS_DENIED) {
        status_out = KTMT("Administrator privileges required to read system history database (SRUM)");
    } else if (status_out.empty()) {
        status_out = std::string(KTMT("SRUM query failed")) + " (CPU=" + std::to_string(qr_cpu) + ", Net=" + std::to_string(qr_net) + ")";
    }
    return false;
}

} // namespace

uint64_t AppHistoryCollector::read_system_taskmgr_reset_time_ft() {
    std::wstring base;
    wchar_t* local_appdata = nullptr;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_appdata)) && local_appdata) {
        base = local_appdata;
        ::CoTaskMemFree(local_appdata);
    } else {
        wchar_t buf[MAX_PATH]{};
        DWORD n = ::GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) base.assign(buf, n);
    }
    if (base.empty()) return 0;

    std::wstring path = base + L"\\Microsoft\\Windows\\TaskManager\\settings.json";
    win::UniqueHandle h(::CreateFileW(path.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h) return 0;

    LARGE_INTEGER fsz{};
    if (!::GetFileSizeEx(h.get(), &fsz) || fsz.QuadPart <= 0 || fsz.QuadPart > 2 * 1024 * 1024) {
        return 0;
    }

    std::string raw(static_cast<size_t>(fsz.QuadPart), '\0');
    DWORD rd = 0;
    if (!::ReadFile(h.get(), raw.data(), static_cast<DWORD>(raw.size()), &rd, nullptr) || rd == 0) {
        return 0;
    }
    raw.resize(rd);

    const size_t key_pos = raw.find("\"AppHistoryLastResetTime\"");
    if (key_pos == std::string::npos) return 0;
    size_t colon = raw.find(':', key_pos + 25);
    if (colon == std::string::npos) return 0;
    ++colon;
    while (colon < raw.size() && (raw[colon] == ' ' || raw[colon] == '\t' || raw[colon] == '\r' || raw[colon] == '\n')) {
        ++colon;
    }
    if (colon >= raw.size()) return 0;

    char* end_ptr = nullptr;
    const double val = std::strtod(raw.c_str() + colon, &end_ptr);
    if (end_ptr == raw.c_str() + colon || val <= static_cast<double>(kOleEpochFileTime) || val > 3.0e17) {
        return 0;
    }
    return static_cast<uint64_t>(val);
}

AppHistoryCollector::AppHistoryCollector() {
    external_reset_time_ft_ = read_system_taskmgr_reset_time_ft();
    last_external_check_ms_ = win::now_monotonic_ms();
}

AppHistoryCollector::~AppHistoryCollector() {
    stop();
}

void AppHistoryCollector::stop() {
    std::thread to_join;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_requested_.store(true, std::memory_order_release);
        on_ready_cb_ = nullptr;
        to_join = std::move(bg_thread_);
    }
    if (to_join.joinable()) {
        to_join.join();
    }
}

void AppHistoryCollector::set_reset_time_ft(uint64_t reset_ft) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (reset_ft > local_reset_time_ft_) {
        local_reset_time_ft_ = reset_ft;
    }
}

uint64_t AppHistoryCollector::reset_time_ft() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return local_reset_time_ft_;
}

uint64_t AppHistoryCollector::effective_reset_time_ft() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::max(local_reset_time_ft_, external_reset_time_ft_);
}

void AppHistoryCollector::set_on_ready_callback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    on_ready_cb_ = std::move(cb);
}

bool AppHistoryCollector::is_srum_loaded() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return srum_loaded_;
}

std::string AppHistoryCollector::srum_status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return srum_status_;
}

void AppHistoryCollector::prewarm_async() {
    std::lock_guard<std::mutex> lock(mutex_);
    start_background_load_locked();
}

void AppHistoryCollector::start_background_load_locked() {
    if (bg_started_ || stop_requested_.load(std::memory_order_acquire)) return;
    bg_started_ = true;

    const uint64_t gen = reset_generation_;
    const uint64_t eff_reset_ft = std::max(local_reset_time_ft_, external_reset_time_ft_);

    bg_thread_ = std::thread([this, gen, eff_reset_ft]() {
        ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

        // Phase 1: Fast installed UWP package scan (< 50ms)
        std::unordered_map<std::string, AppHistoryEntry> pkgs;
        scan_installed_packages_into(pkgs);

        std::unordered_set<std::string> known_pkgs;
        known_pkgs.reserve(pkgs.size());
        for (const auto& [k, v] : pkgs) {
            known_pkgs.insert(k);
        }

        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_packages_.items = std::move(pkgs);
            pending_packages_.ready = true;
            cb = on_ready_cb_;
        }
        if (cb) cb();

        if (stop_requested_.load(std::memory_order_acquire)) {
            return;
        }

        // Phase 2: Query live SRUM stats via native srumapi.dll (~40ms, matches Windows Task Manager 1:1)
        std::unordered_map<std::string, AppHistoryEntry> srum_items;
        std::string status;
        const bool loaded = try_seed_from_srum_api(known_pkgs, eff_reset_ft, srum_items, status);

        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_srum_.ready = true;
            pending_srum_.loaded = loaded;
            pending_srum_.generation = gen;
            pending_srum_.status = std::move(status);
            pending_srum_.items = std::move(srum_items);
            cb = on_ready_cb_;
        }
        if (cb) cb();
    });
}

void AppHistoryCollector::apply_pending_bg_locked() {
    if (pending_packages_.ready) {
        pending_packages_.ready = false;
        packages_scanned_ = true;
        for (auto& [k, v] : pending_packages_.items) {
            auto& dst = entries_[k];
            if (dst.package_family_name.empty()) {
                dst = std::move(v);
            } else {
                dst.is_packaged = true;
                if ((dst.app_name.empty() || dst.app_name == dst.package_family_name) && !v.app_name.empty()) {
                    dst.app_name = std::move(v.app_name);
                }
                if (dst.publisher.empty() && !v.publisher.empty()) {
                    dst.publisher = std::move(v.publisher);
                }
                if (dst.icon_path.empty() && !v.icon_path.empty()) {
                    dst.icon_path = std::move(v.icon_path);
                }
            }
        }
        pending_packages_.items.clear();
    }

    if (pending_srum_.ready) {
        pending_srum_.ready = false;
        srum_loaded_ = pending_srum_.loaded;
        srum_status_ = std::move(pending_srum_.status);
        // Only apply SRUM metrics if no reset happened while SRUM was loading
        if (pending_srum_.loaded && pending_srum_.generation == reset_generation_) {
            for (auto& [k, v] : pending_srum_.items) {
                auto& dst = entries_[k];
                if (dst.package_family_name.empty()) {
                    dst = std::move(v);
                } else {
                    dst.cpu_time_ms += v.cpu_time_ms;
                    dst.network_bytes += v.network_bytes;
                    dst.metered_network_bytes += v.metered_network_bytes;
                    dst.tile_updates_bytes += v.tile_updates_bytes;
                }
            }
        }
        pending_srum_.items.clear();
    }
}

void AppHistoryCollector::sync_external_reset_time_locked() {
    const uint64_t now_ms = win::now_monotonic_ms();
    if (now_ms - last_external_check_ms_ < 2000) {
        return;
    }
    last_external_check_ms_ = now_ms;

    const uint64_t ext_ft = read_system_taskmgr_reset_time_ft();
    const uint64_t prev_eff = std::max(local_reset_time_ft_, external_reset_time_ft_);
    if (ext_ft > prev_eff) {
        external_reset_time_ft_ = ext_ft;
        ++reset_generation_;
        suppress_initial_cpu_add_ = true;
        for (auto& [k, v] : entries_) {
            v.cpu_time_ms = 0;
            v.network_bytes = 0;
            v.metered_network_bytes = 0;
            v.tile_updates_bytes = 0;
        }
        prev_pid_cpu_100ns_.clear();
    }
}

void AppHistoryCollector::collect(
    const std::vector<ProcessInfo>& processes,
    double sample_interval_sec,
    std::vector<AppHistoryEntry>& out_history) {
    std::lock_guard<std::mutex> lock(mutex_);

    start_background_load_locked();
    apply_pending_bg_locked();
    sync_external_reset_time_locked();

    const uint64_t eff_reset_ft = std::max(local_reset_time_ft_, external_reset_time_ft_);
    const bool skip_initial_lifetime_cpu = srum_loaded_ || suppress_initial_cpu_add_ || (eff_reset_ft > 0);

    std::unordered_map<uint32_t, uint64_t> next_pid_cpu;
    next_pid_cpu.reserve(processes.size());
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
            if (!skip_initial_lifetime_cpu) {
                entry.cpu_time_ms += p.cpu_time_100ns / 10000ULL;
            }
        } else if (p.cpu_time_100ns >= prev_it->second) {
            uint64_t delta_100ns = p.cpu_time_100ns - prev_it->second;
            entry.cpu_time_ms += delta_100ns / 10000ULL;
        }
        if (!srum_loaded_ && sample_interval_sec > 0.0 && p.network_bytes_per_sec > 0.0) {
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
    std::lock_guard<std::mutex> lock(mutex_);
    const uint64_t now_ft = current_utc_filetime();
    if (now_ft > local_reset_time_ft_) {
        local_reset_time_ft_ = now_ft;
    }
    ++reset_generation_;
    suppress_initial_cpu_add_ = true;
    for (auto& [k, v] : entries_) {
        v.cpu_time_ms = 0;
        v.network_bytes = 0;
        v.metered_network_bytes = 0;
        v.tile_updates_bytes = 0;
    }
    prev_pid_cpu_100ns_.clear();
}

} // namespace ktm
