#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ktm {

struct RgbaImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> pixels; // Tightly packed RGBA8888 (width * height * 4)

    [[nodiscard]] bool valid() const noexcept {
        return width > 0 && height > 0 && pixels.size() == static_cast<std::size_t>(width) * height * 4;
    }
};

using RgbaImagePtr = std::shared_ptr<const RgbaImage>;

class IconCache {
public:
    IconCache();
    ~IconCache();

    IconCache(const IconCache&) = delete;
    IconCache& operator=(const IconCache&) = delete;

    // Extracts and caches a small (16x16 or 32x32) RGBA icon for an executable or file path.
    // Thread-safe. Falls back to the default Windows application icon if path is empty or invalid.
    RgbaImagePtr get_icon_for_path(const std::string& file_path, bool large_icon = false);

    // Extracts and caches an RGBA icon at the requested square pixel size (e.g. 32, 64, 96)
    // using PrivateExtractIconsW for sharp high-DPI display in headers/cards.
    RgbaImagePtr get_icon_for_path_sized(const std::string& file_path, int pixel_size = 64);

    // Non-blocking variant for UI threads: returns the cached icon immediately, or nullptr after
    // queueing the path for extraction on a low-priority background worker. Use this for large,
    // cold path sets (e.g. App History / SRUM entries) where synchronous Shell/WIC extraction of
    // hundreds of rarely-run executables would freeze the UI for seconds.
    RgbaImagePtr try_get_icon_for_path(const std::string& file_path, bool large_icon = false);

    // Invoked from the background worker (throttled, and once when the queue drains) after queued
    // icons have been extracted, so the UI can schedule a repaint. Pass nullptr to clear.
    void set_async_ready_callback(std::function<void()> cb);

    // Extracts an icon directly from a top-level HWND (WM_GETICON / GCLP_HICONSM), falling back to path.
    RgbaImagePtr get_icon_for_window(uint64_t hwnd_value, const std::string& fallback_path = {});

    // Extracts and caches the UWP/MSIX package logo (matching the specific AUMID's <Application> block
    // in AppxManifest.xml when provided, then falling back to package logo / executable path).
    RgbaImagePtr get_icon_for_package(
        const std::string& package_full_name,
        const std::string& fallback_path = {},
        const std::string& aumid = {});

    // Returns the cached Windows 11 WorkUnit icon from Taskmgr.exe resources
    // (Light: 0x781E..0x7827, Dark: 0x7828..0x7831) for translated Kind 1..11.
    RgbaImagePtr get_icon_for_work_unit(
        uint32_t work_unit_kind,
        const std::string& fallback_path = {},
        bool is_dark = false);

    // Loads an account picture (Avatar) file at the requested square size. Falls back to the
    // Windows default user tile (ProgramData\Microsoft\User Account Pictures\user-192.png).
    RgbaImagePtr get_user_picture(const std::string& file_path, int pixel_size = 32);

    // Returns the cached generic Windows application icon (Windows 11 imageres.dll #15).
    RgbaImagePtr default_app_icon(bool large_icon = false);

    // Returns the cached Windows Service Host icon (imageres.dll #68).
    RgbaImagePtr service_host_icon(bool large_icon = false);

    // Returns the cached Windows Service dual-gear icon (filemgmt.dll #236).
    RgbaImagePtr service_icon(bool large_icon = false);

    // Returns the cached Windows UAC administrator shield icon (SIID_SHIELD / imageres.dll #78).
    RgbaImagePtr uac_shield_icon(bool large_icon = false);

    void clear();
    [[nodiscard]] std::size_t cached_count() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ktm
