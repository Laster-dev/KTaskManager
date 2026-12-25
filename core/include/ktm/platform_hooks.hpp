#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ktm::platform {

// Cross-platform OS bridge for the KTUI frontend.
// Desktop backends (Windows, and future Linux / macOS) implement these in
// core/src/platform_<os>.cpp, while the WebAssembly demo implements them in
// wasm/mock_core.cpp so ui/ stays free of platform-specific system headers.

bool copy_text_to_clipboard(const std::string& utf8_text);
std::vector<std::string> enumerate_system_font_families();
bool system_prefers_dark_theme() noexcept;
bool is_ctrl_key_held() noexcept;
void open_system_uri(const std::string& uri);
void trim_current_process_memory() noexcept;
std::string current_executable_path();
std::string default_service_icon_path();
std::string native_task_manager_icon_path();
bool relaunch_current_executable();

} // namespace ktm::platform
