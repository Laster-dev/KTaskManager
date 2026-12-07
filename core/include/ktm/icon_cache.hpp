#pragma once

#include <cstdint>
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

    // Extracts an icon directly from a top-level HWND (WM_GETICON / GCLP_HICONSM), falling back to path.
    RgbaImagePtr get_icon_for_window(uint64_t hwnd_value, const std::string& fallback_path = {});

    // Returns the cached generic Windows application icon.
    RgbaImagePtr default_app_icon(bool large_icon = false);

    void clear();
    [[nodiscard]] std::size_t cached_count() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ktm
