#include "ktm/app_history_collector.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <Windows.h>

namespace ktm {

namespace {

// Extract friendly package family name from PackageFullName (Name_Version_Arch_ResourceId_PublisherId)
std::string extract_package_base_name(const std::string& full_name) {
    auto pos = full_name.find('_');
    if (pos == std::string::npos) {
        return full_name;
    }
    return full_name.substr(0, pos);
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
        std::string full_name = win::wide_to_utf8(subkey_name, static_cast<int>(name_len));
        name_len = 256;

        std::string base = extract_package_base_name(full_name);
        if (base.empty()) {
            continue;
        }
        auto& entry = entries_[base];
        if (entry.package_family_name.empty()) {
            entry.package_family_name = base;
            entry.app_name = base;

            win::UniqueRegKey pkg_key;
            if (::RegOpenKeyExW(root.get(), subkey_name, 0, KEY_READ, pkg_key.put()) == ERROR_SUCCESS) {
                wchar_t val[512]{};
                DWORD val_bytes = sizeof(val);
                DWORD type = 0;
                if (::RegQueryValueExW(pkg_key.get(), L"DisplayName", nullptr, &type,
                                       reinterpret_cast<LPBYTE>(val), &val_bytes) == ERROR_SUCCESS &&
                    type == REG_SZ) {
                    std::string disp = win::wide_to_utf8(val);
                    // Ignore ms-resource indirect strings; fallback to readable base name
                    if (!disp.empty() && disp.rfind("@{", 0) != 0 && disp.rfind("ms-resource:", 0) != 0) {
                        entry.app_name = disp;
                    }
                }
                val_bytes = sizeof(val);
                if (entry.icon_path.empty() &&
                    ::RegQueryValueExW(pkg_key.get(), L"PackageRootFolder", nullptr, &type,
                                       reinterpret_cast<LPBYTE>(val), &val_bytes) == ERROR_SUCCESS &&
                    type == REG_SZ) {
                    std::wstring root_dir(val);
                    if (!root_dir.empty()) {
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
    }
}

void AppHistoryCollector::collect(
    const std::vector<ProcessInfo>& processes,
    double sample_interval_sec,
    std::vector<AppHistoryEntry>& out_history) {
    scan_installed_packages();

    std::unordered_map<uint32_t, uint64_t> next_pid_cpu;
    for (const auto& p : processes) {
        std::string base;
        if (!p.package_full_name.empty()) {
            base = extract_package_base_name(p.package_full_name);
        } else if (!p.image_path.empty()) {
            std::string lp = win::to_lower_ascii(p.image_path);
            if (lp.find("\\windowsapps\\") != std::string::npos ||
                lp.find("\\systemapps\\") != std::string::npos) {
                base = p.name;
            }
        }
        if (base.empty()) {
            continue;
        }
        next_pid_cpu[p.pid] = p.cpu_time_100ns;

        auto& entry = entries_[base];
        if (entry.package_family_name.empty()) {
            entry.package_family_name = base;
            entry.app_name = !p.display_name.empty() ? p.display_name : base;
        } else if (!p.display_name.empty() && entry.app_name == entry.package_family_name) {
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
            // Seed with cumulative CPU time already consumed by this running app process
            entry.cpu_time_ms += p.cpu_time_100ns / 10000ULL;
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
