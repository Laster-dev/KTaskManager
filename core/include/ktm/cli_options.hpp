#pragma once

#include <charconv>
#include <cstdint>
#include <string_view>

namespace ktm {

inline bool parse_positive_count(std::string_view text, uint32_t& value) noexcept {
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    uint32_t number = 0;
    const auto result = std::from_chars(text.data(), end, number);
    if (result.ec != std::errc{} || result.ptr != end || number == 0) return false;
    value = number;
    return true;
}

} // namespace ktm
