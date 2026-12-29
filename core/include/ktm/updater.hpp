#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

#ifndef KTM_APP_VERSION
#define KTM_APP_VERSION "0.1.0"
#endif

namespace ktm {

enum class UpdateMirrorMode : int {
    Direct = 0,   // Direct connection to GitHub
    GhProxy = 1,  // https://gh-proxy.org/
    GhFast = 2,   // https://ghfast.top/
    Custom = 3    // User-specified mirror prefix
};

enum class UpdateBehavior : int {
    NotifyOnly = 0,       // Notify user when a new version is available
    AutoDownload = 1,     // Auto-download and verify, then notify to restart
    AutoUpdate = 2        // Auto-download, verify, and restart to apply immediately
};

struct SemVer {
    int major = 0;
    int minor = 0;
    int patch = 0;
    std::string prerelease;
    bool valid = false;
};

struct UpdateProxyConfig {
    UpdateMirrorMode mirror_mode = UpdateMirrorMode::Direct;
    std::string custom_mirror_url;  // e.g. "https://gh-proxy.org/"
    std::string proxy_url;          // Optional HTTP proxy e.g. "http://127.0.0.1:7890" (empty = system proxy)
};

struct UpdateReleaseInfo {
    std::string tag_name;           // e.g. "v0.2.0"
    std::string version;            // normalized e.g. "0.2.0"
    std::string release_url;        // e.g. "https://github.com/Laster-dev/KTaskManager/releases/tag/v0.2.0"
    std::string asset_name;         // e.g. "KTaskManager-windows-x64.exe" or "KTaskManager-windows-arm64.exe"
    std::string download_url;       // original GitHub download URL
    std::string sha256_url;         // original GitHub SHA256SUMS.txt URL
    std::string expected_sha256;    // lowercase 64-hex if known from API digest or SHA256SUMS.txt
    std::string release_notes;      // brief release notes body
    uint64_t asset_size = 0;
};

struct UpdateCheckResult {
    bool ok = false;
    bool has_update = false;
    bool used_mirror = false;
    std::string current_version;
    UpdateReleaseInfo release;
    std::string error_message;
};

struct UpdateDownloadResult {
    bool ok = false;
    bool verified_sha256 = false;
    bool used_mirror = false;
    std::string local_file_path;
    std::string actual_sha256;
    std::string error_message;
};

class Updater {
public:
    static constexpr const char* kRepoOwner = "Laster-dev";
    static constexpr const char* kRepoName = "KTaskManager";
#if defined(_M_ARM64) || defined(__aarch64__)
    static constexpr const char* kDefaultAssetName = "KTaskManager-windows-arm64.exe";
#else
    static constexpr const char* kDefaultAssetName = "KTaskManager-windows-x64.exe";
#endif

    [[nodiscard]] static const char* current_version() noexcept { return KTM_APP_VERSION; }

    // Pure logic helpers (unit-testable without network)
    [[nodiscard]] static SemVer parse_semver(const std::string& raw);
    [[nodiscard]] static int compare_semver(const SemVer& a, const SemVer& b) noexcept;
    [[nodiscard]] static bool is_newer_version(const std::string& candidate, const std::string& current);

    [[nodiscard]] static std::string mirror_prefix_for(const UpdateProxyConfig& cfg);
    [[nodiscard]] static std::string apply_mirror_url(const std::string& github_url, const UpdateProxyConfig& cfg);
    [[nodiscard]] static std::string parse_sha256_from_sums(const std::string& sums_text, const std::string& asset_name);
    [[nodiscard]] static std::string extract_release_notes_from_atom(const std::string& atom_xml, const std::string& tag_name);

    // Network operations (blocking; call from a worker thread)
    [[nodiscard]] static UpdateCheckResult check_for_updates(
        const UpdateProxyConfig& proxy_cfg,
        const std::atomic<bool>* cancel = nullptr);

    using ProgressCallback = std::function<void(uint64_t downloaded_bytes, uint64_t total_bytes)>;

    [[nodiscard]] static UpdateDownloadResult download_release(
        const UpdateReleaseInfo& release,
        const UpdateProxyConfig& proxy_cfg,
        ProgressCallback on_progress = nullptr,
        const std::atomic<bool>* cancel = nullptr);

    // SHA-256 computation using Windows BCrypt
    [[nodiscard]] static std::string compute_file_sha256(const std::string& file_path);

    // Self-replacement update workflow
    // Launches the downloaded new binary with `--apply-update <current_pid> <current_exe>`.
    // Caller should release single-instance mutex and exit immediately when this returns true.
    [[nodiscard]] static bool launch_apply_update(const std::string& downloaded_exe_path,
                                                  std::string* out_error = nullptr);

    // Call at the very beginning of main().
    // Returns true if this process was an `--apply-update` helper and should exit now.
    // If `--cleanup-update` was passed, schedules background cleanup and returns false.
    [[nodiscard]] static bool handle_update_cli(int argc, char** argv);
};

} // namespace ktm
