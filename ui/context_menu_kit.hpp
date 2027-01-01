#pragma once

#include <kernetile.hpp>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace ktm::ui {

// ============================================================================
// 24x24 Fluent 2 Vector Icons (SVG Path data for MenuFlyoutItem & Action Bars)
// ============================================================================
namespace menu_icons {

// End task / Terminate (circle with X)
inline constexpr const char* kEndTask =
    "M12 2a10 10 0 1 0 0 20 10 10 0 0 0 0-20Zm0 1.5a8.5 8.5 0 1 1 0 17 8.5 8.5 0 0 1 0-17Zm-3.28 4.72a.75.75 0 0 0-1.06 1.06L10.94 12l-3.28 3.28a.75.75 0 1 0 1.06 1.06L12 13.06l3.28 3.28a.75.75 0 1 0 1.06-1.06L13.06 12l3.28-3.28a.75.75 0 0 0-1.06-1.06L12 10.94 8.72 7.72Z";

// Process tree / hierarchy
inline constexpr const char* kProcessTree =
    "M4.5 3.5h5a1 1 0 0 1 1 1v3a1 1 0 0 1-1 1H7.75v3.25H13.5v-1.25a1 1 0 0 1 1-1h5a1 1 0 0 1 1 1v3a1 1 0 0 1-1 1h-5a1 1 0 0 1-1-1v-.25H7.75v4.5H13.5v-1.25a1 1 0 0 1 1-1h5a1 1 0 0 1 1 1v3a1 1 0 0 1-1 1h-5a1 1 0 0 1-1-1v-.25H7a.75.75 0 0 1-.75-.75V8.5H4.5a1 1 0 0 1-1-1v-3a1 1 0 0 1 1-1Zm.5 1.5v2h4V5H5Zm10 6v2h4v-2h-4Zm0 6v2h4v-2h-4Z";

// Restart / Refresh
inline constexpr const char* kRestart =
    "M12 4.5a7.5 7.5 0 1 0 7.12 9.86.75.75 0 0 1 1.42.47A9 9 0 1 1 18.2 5.4l1.05-1.05a.75.75 0 0 1 1.28.53V9a.75.75 0 0 1-.75.75h-4.12a.75.75 0 0 1-.53-1.28l1.97-1.97A7.46 7.46 0 0 0 12 4.5Z";

// Open folder / File location
inline constexpr const char* kFolderOpen =
    "M3.75 4.5A2.25 2.25 0 0 0 1.5 6.75v10.5A2.25 2.25 0 0 0 3.75 19.5h15.5a2.25 2.25 0 0 0 2.2-1.8l1.2-6a2 2 0 0 0-1.96-2.4H18.5V7.75a2.25 2.25 0 0 0-2.25-2.25h-5.06l-1.44-1.29A2.25 2.25 0 0 0 8.25 3.75H3.75v.75Zm-.75 2.25c0-.41.34-.75.75-.75h4.5c.19 0 .37.07.5.2l1.64 1.47c.14.12.31.18.5.18h5.36c.41 0 .75.34.75.75V9.3H6.72a2.25 2.25 0 0 0-2.18 1.7L3 16.5V6.75Zm2.99 4.62a.75.75 0 0 1 .73-.57h13.97a.5.5 0 0 1 .49.6l-1.2 6a.75.75 0 0 1-.73.6H4.18l1.81-6.63Z";

// Properties / Info circle
inline constexpr const char* kInfo =
    "M12 2a10 10 0 1 0 0 20 10 10 0 0 0 0-20Zm0 1.5a8.5 8.5 0 1 1 0 17 8.5 8.5 0 0 1 0-17Zm0 4a1 1 0 1 0 0 2 1 1 0 0 0 0-2Zm-.75 3.75v5.5a.75.75 0 0 0 1.5 0v-5.5a.75.75 0 0 0-1.5 0Z";

// Search / Online search
inline constexpr const char* kSearch =
    "M10.5 3.5a7 7 0 1 0 4.38 12.46l4.33 4.33a.75.75 0 1 0 1.06-1.06l-4.33-4.33A7 7 0 0 0 10.5 3.5Zm0 1.5a5.5 5.5 0 1 1 0 11 5.5 5.5 0 0 1 0-11Z";

// Inspector / Deep details (pulse / diagnostics)
inline constexpr const char* kInspector =
    "M3.75 4.5A1.75 1.75 0 0 0 2 6.25v11.5c0 .97.78 1.75 1.75 1.75h16.5c.97 0 1.75-.78 1.75-1.75V6.25a1.75 1.75 0 0 0-1.75-1.75H3.75ZM3.5 6.25a.25.25 0 0 1 .25-.25h16.5a.25.25 0 0 1 .25.25v11.5a.25.25 0 0 1-.25.25H3.75a.25.25 0 0 1-.25-.25V6.25Zm6.03 1.88a.75.75 0 0 1 .72.52l1.82 5.46 1.24-2.85a.75.75 0 0 1 .69-.45h3.25a.75.75 0 0 1 0 1.5h-2.76l-1.79 4.1a.75.75 0 0 1-1.4-.06L9.45 10.8l-1.01 2.26a.75.75 0 0 1-.69.44H5.75a.75.75 0 0 1 0-1.5h1.51l1.56-3.48a.75.75 0 0 1 .71-.39Z";

// Go to / Jump arrow
inline constexpr const char* kGoTo =
    "M5.25 12a.75.75 0 0 1 .75-.75h10.19l-3.72-3.72a.75.75 0 1 1 1.06-1.06l5 5a.75.75 0 0 1 0 1.06l-5 5a.75.75 0 1 1-1.06-1.06l3.72-3.72H6a.75.75 0 0 1-.75-.75Z";

// Switch to window
inline constexpr const char* kWindowSwitch =
    "M4.75 4A2.75 2.75 0 0 0 2 6.75v10.5A2.75 2.75 0 0 0 4.75 20h14.5A2.75 2.75 0 0 0 22 17.25V6.75A2.75 2.75 0 0 0 19.25 4H4.75ZM3.5 6.75c0-.69.56-1.25 1.25-1.25h14.5c.69 0 1.25.56 1.25 1.25V8.5h-17V6.75Zm0 3.25h17v7.25c0 .69-.56 1.25-1.25 1.25H4.75c-.69 0-1.25-.56-1.25-1.25V10Z";

// Bring to front / Layers
inline constexpr const char* kBringFront =
    "M4.75 3.5A1.75 1.75 0 0 0 3 5.25v9.5c0 .97.78 1.75 1.75 1.75H7.5v2.25c0 .97.78 1.75 1.75 1.75h9.5c.97 0 1.75-.78 1.75-1.75v-9.5c0-.97-.78-1.75-1.75-1.75H16.5V5.25c0-.97-.78-1.75-1.75-1.75h-10ZM4.5 5.25a.25.25 0 0 1 .25-.25h10a.25.25 0 0 1 .25.25v9.5a.25.25 0 0 1-.25.25h-10a.25.25 0 0 1-.25-.25v-9.5ZM16.5 9h2.25a.25.25 0 0 1 .25.25v9.5a.25.25 0 0 1-.25.25h-9.5a.25.25 0 0 1-.25-.25V16.5h5.75c.97 0 1.75-.78 1.75-1.75V9Z";

// Minimize window
inline constexpr const char* kMinimize =
    "M5 12.25a.75.75 0 0 1 .75-.75h12.5a.75.75 0 0 1 0 1.5H5.75a.75.75 0 0 1-.75-.75Z";

// Maximize window
inline constexpr const char* kMaximize =
    "M5.75 4.5A1.75 1.75 0 0 0 4 6.25v11.5c0 .97.78 1.75 1.75 1.75h12.5c.97 0 1.75-.78 1.75-1.75V6.25a1.75 1.75 0 0 0-1.75-1.75H5.75ZM5.5 6.25a.25.25 0 0 1 .25-.25h12.5a.25.25 0 0 1 .25.25v11.5a.25.25 0 0 1-.25.25H5.75a.25.25 0 0 1-.25-.25V6.25Z";

// Close / X
inline constexpr const char* kClose =
    "M6.22 6.22a.75.75 0 0 1 1.06 0L12 10.94l4.72-4.72a.75.75 0 1 1 1.06 1.06L13.06 12l4.72 4.72a.75.75 0 1 1-1.06 1.06L12 13.06l-4.72 4.72a.75.75 0 0 1-1.06-1.06L10.94 12 6.22 7.28a.75.75 0 0 1 0-1.06Z";

// Pause
inline constexpr const char* kPause =
    "M7.75 4.5A1.25 1.25 0 0 0 6.5 5.75v12.5a1.25 1.25 0 0 0 2.5 0V5.75A1.25 1.25 0 0 0 7.75 4.5Zm8.5 0A1.25 1.25 0 0 0 15 5.75v12.5a1.25 1.25 0 0 0 2.5 0V5.75a1.25 1.25 0 0 0-1.25-1.25Z";

// Play / Resume / Start / Enable
inline constexpr const char* kPlay =
    "M7.5 5.9a1.25 1.25 0 0 1 1.88-1.08l10.2 6.1a1.25 1.25 0 0 1 0 2.16l-10.2 6.1A1.25 1.25 0 0 1 7.5 18.1Z"
    "M9 6.34v11.32L18.47 12Z";

// Stop (square)
inline constexpr const char* kStop =
    "M6.5 5.5h11a1 1 0 0 1 1 1v11a1 1 0 0 1-1 1h-11a1 1 0 0 1-1-1v-11a1 1 0 0 1 1-1Zm.5 1.5v10h10V7H7Z";

// Disable / Ban circle
inline constexpr const char* kDisable =
    "M12 2a10 10 0 1 0 0 20 10 10 0 0 0 0-20ZM3.5 12a8.46 8.46 0 0 1 1.98-5.46l11.98 11.98A8.5 8.5 0 0 1 3.5 12Zm15.02 5.46L6.54 5.48A8.5 8.5 0 0 1 18.52 17.46Z";

// Copy
inline constexpr const char* kCopy =
    "M9 3.5A2.5 2.5 0 0 0 6.5 6v9A2.5 2.5 0 0 0 9 17.5h7a2.5 2.5 0 0 0 2.5-2.5V6A2.5 2.5 0 0 0 16 3.5H9ZM8 6a1 1 0 0 1 1-1h7a1 1 0 0 1 1 1v9a1 1 0 0 1-1 1H9a1 1 0 0 1-1-1V6ZM4.5 8.5v9A3.5 3.5 0 0 0 8 21h7a.75.75 0 0 0 0-1.5H8a2 2 0 0 1-2-2v-9a.75.75 0 0 0-1.5 0Z";

// Disconnect / Unlink
inline constexpr const char* kDisconnect =
    "M13.068 4.568a4.5 4.5 0 0 1 6.364 6.364l-2.121 2.121a.75.75 0 0 1-1.061-1.061l2.121-2.121"
    "a3 3 0 0 0-4.242-4.242l-2.121 2.121a.75.75 0 0 1-1.061-1.061Z"
    "M10.932 19.432a4.5 4.5 0 0 1-6.364-6.364l2.121-2.121a.75.75 0 0 1 1.061 1.061l-2.121 2.121"
    "a3 3 0 0 0 4.242 4.242l2.121-2.121a.75.75 0 0 1 1.061 1.061Z"
    "M4.22 4.22a.75.75 0 0 1 1.06 0l14.5 14.5a.75.75 0 1 1-1.06 1.06l-14.5-14.5a.75.75 0 0 1 0-1.06Z";

// Sign out / Logoff
inline constexpr const char* kSignOut =
    "M5.75 3.5A2.25 2.25 0 0 0 3.5 5.75v12.5A2.25 2.25 0 0 0 5.75 20.5h5.5a.75.75 0 0 0 0-1.5h-5.5a.75.75 0 0 1-.75-.75V5.75a.75.75 0 0 1 .75-.75h5.5a.75.75 0 0 0 0-1.5h-5.5Zm10.03 4.22a.75.75 0 0 0-1.06 1.06l2.47 2.47H9.75a.75.75 0 0 0 0 1.5h7.44l-2.47 2.47a.75.75 0 1 0 1.06 1.06l3.75-3.75a.75.75 0 0 0 0-1.06l-3.75-3.75Z";

// Users / Account
inline constexpr const char* kUsers =
    "M12 3.5a4 4 0 1 0 0 8 4 4 0 0 0 0-8ZM9.5 7.5a2.5 2.5 0 1 1 5 0 2.5 2.5 0 0 1-5 0ZM6.75 13.5A3.25 3.25 0 0 0 3.5 16.75v1.5c0 .97.78 1.75 1.75 1.75h13.5c.97 0 1.75-.78 1.75-1.75v-1.5a3.25 3.25 0 0 0-3.25-3.25H6.75ZM5 16.75c0-.97.78-1.75 1.75-1.75h10.5c.97 0 1.75.78 1.75 1.75v1.5a.25.25 0 0 1-.25.25H5.25a.25.25 0 0 1-.25-.25v-1.5Z";

// Trash / Delete
inline constexpr const char* kTrash =
    "M9.75 3a1.75 1.75 0 0 0-1.75 1.75V5.5H4.25a.75.75 0 0 0 0 1.5h1.05l.9 11.4A2.25 2.25 0 0 0 8.44 20.5h7.12a2.25 2.25 0 0 0 2.24-2.1l.9-11.4h1.05a.75.75 0 0 0 0-1.5H16v-.75A1.75 1.75 0 0 0 14.25 3h-4.5Zm4.75 2.5h-5v-.75a.25.25 0 0 1 .25-.25h4.5a.25.25 0 0 1 .25.25v.75ZM6.8 7h10.4l-.89 11.28a.75.75 0 0 1-.75.72H8.44a.75.75 0 0 1-.75-.72L6.8 7Z";

// Lock / File lock inspector
inline constexpr const char* kLock =
    "M8 8.5V7a4 4 0 1 1 8 0v1.5h1.25A2.25 2.25 0 0 1 19.5 10.75v8A2.25 2.25 0 0 1 17.25 21H6.75A2.25 2.25 0 0 1 4.5 18.75v-8A2.25 2.25 0 0 1 6.75 8.5H8Zm1.5 0h5V7a2.5 2.5 0 0 0-5 0v1.5ZM6.75 10a.75.75 0 0 0-.75.75v8c0 .41.34.75.75.75h10.5c.41 0 .75-.34.75-.75v-8a.75.75 0 0 0-.75-.75H6.75Z";

// Dump / Document
inline constexpr const char* kDump =
    "M6.75 3A2.25 2.25 0 0 0 4.5 5.25v13.5A2.25 2.25 0 0 0 6.75 21h10.5a2.25 2.25 0 0 0 2.25-2.25V8.81a2.25 2.25 0 0 0-.66-1.59l-3.56-3.56A2.25 2.25 0 0 0 13.69 3H6.75ZM6 5.25c0-.41.34-.75.75-.75H13v3.75c0 .97.78 1.75 1.75 1.75H18v8.75c0 .41-.34.75-.75.75H6.75a.75.75 0 0 1-.75-.75V5.25ZM14.5 4.81 17.69 8h-2.94a.25.25 0 0 1-.25-.25V4.81Z";

// Wait chain / Link
inline constexpr const char* kWaitChain =
    "M8.75 7.5a4.5 4.5 0 0 0 0 9h2a.75.75 0 0 0 0-1.5h-2a3 3 0 1 1 0-6h2a.75.75 0 0 0 0-1.5Z"
    "M13.25 7.5a.75.75 0 0 0 0 1.5h2a3 3 0 1 1 0 6h-2a.75.75 0 0 0 0 1.5h2a4.5 4.5 0 1 0 0-9Z"
    "M8.75 12a.75.75 0 0 1 .75-.75h5a.75.75 0 0 1 0 1.5h-5a.75.75 0 0 1-.75-.75Z";

// Priority / Gauge / Sliders
inline constexpr const char* kPriority =
    "M4.75 6.5a.75.75 0 0 1 .75-.75h4.6a2.5 2.5 0 0 1 4.8 0h3.6a.75.75 0 0 1 0 1.5h-3.6a2.5 2.5 0 0 1-4.8 0H5.5a.75.75 0 0 1-.75-.75ZM12.5 5.5a1 1 0 1 0 0 2 1 1 0 0 0 0-2ZM4.75 12a.75.75 0 0 1 .75-.75h1.6a2.5 2.5 0 0 1 4.8 0h6.6a.75.75 0 0 1 0 1.5h-6.6a2.5 2.5 0 0 1-4.8 0H5.5a.75.75 0 0 1-.75-.75ZM9.5 11a1 1 0 1 0 0 2 1 1 0 0 0 0-2Zm-4.75 6.5a.75.75 0 0 1 .75-.75h7.6a2.5 2.5 0 0 1 4.8 0h.6a.75.75 0 0 1 0 1.5h-.6a2.5 2.5 0 0 1-4.8 0H5.5a.75.75 0 0 1-.75-.75ZM15.5 16.5a1 1 0 1 0 0 2 1 1 0 0 0 0-2Z";

// CPU / Affinity / Chip
inline constexpr const char* kChip =
    "M8.5 3.25a.75.75 0 0 1 1.5 0V5h4V3.25a.75.75 0 0 1 1.5 0V5h.75A2.75 2.75 0 0 1 19 7.75v.75h1.75a.75.75 0 0 1 0 1.5H19v4h1.75a.75.75 0 0 1 0 1.5H19v.75A2.75 2.75 0 0 1 16.25 19h-.75v1.75a.75.75 0 0 1-1.5 0V19h-4v1.75a.75.75 0 0 1-1.5 0V19h-.75A2.75 2.75 0 0 1 5 16.25v-.75H3.25a.75.75 0 0 1 0-1.5H5v-4H3.25a.75.75 0 0 1 0-1.5H5v-.75A2.75 2.75 0 0 1 7.75 5h.75V3.25Zm-.75 3.25c-.69 0-1.25.56-1.25 1.25v8.5c0 .69.56 1.25 1.25 1.25h8.5c.69 0 1.25-.56 1.25-1.25v-8.5c0-.69-.56-1.25-1.25-1.25h-8.5ZM9.75 9h4.5a.75.75 0 0 1 .75.75v4.5a.75.75 0 0 1-.75.75h-4.5a.75.75 0 0 1-.75-.75v-4.5A.75.75 0 0 1 9.75 9Zm.75 1.5v3h3v-3h-3Z";

// Services / Gear. Counter-wound contours keep the teeth and hub hollow at menu size.
inline constexpr const char* kServices =
    "M18.32 9.62L19.8 9.69Q20.8 9.74 20.8 10.74V13.26Q20.8 14.26 19.8 14.31L18.32 14.38"
    "A6.75 6.75 0 0 1 17.22 16.28L17.9 17.6Q18.36 18.49 17.49 18.99L15.31 20.25Q14.44 20.75 13.9 19.91L13.1 18.66"
    "A6.75 6.75 0 0 1 10.9 18.66L10.1 19.91Q9.56 20.75 8.69 20.25L6.51 18.99Q5.64 18.49 6.1 17.6L6.78 16.28"
    "A6.75 6.75 0 0 1 5.68 14.38L4.2 14.31Q3.2 14.26 3.2 13.26V10.74Q3.2 9.74 4.2 9.69L5.68 9.62"
    "A6.75 6.75 0 0 1 6.78 7.72L6.1 6.4Q5.64 5.51 6.51 5.01L8.69 3.75Q9.56 3.25 10.1 4.09L10.9 5.34"
    "A6.75 6.75 0 0 1 13.1 5.34L13.9 4.09Q14.44 3.25 15.31 3.75L17.49 5.01Q18.36 5.51 17.9 6.4L17.22 7.72"
    "A6.75 6.75 0 0 1 18.32 9.62Z"
    "M17.15 13.03L19.3 12.88V11.12L17.15 10.97"
    "A5.25 5.25 0 0 0 15.47 8.06L16.41 6.12L14.89 5.24L13.68 7.03"
    "A5.25 5.25 0 0 0 10.32 7.03L9.11 5.24L7.59 6.12L8.53 8.06"
    "A5.25 5.25 0 0 0 6.85 10.97L4.7 11.12V12.88L6.85 13.03"
    "A5.25 5.25 0 0 0 8.53 15.94L7.59 17.88L9.11 18.76L10.32 16.97"
    "A5.25 5.25 0 0 0 13.68 16.97L14.89 18.76L16.41 17.88L15.47 15.94"
    "A5.25 5.25 0 0 0 17.15 13.03Z"
    "M12 8.75a3.25 3.25 0 1 1 0 6.5a3.25 3.25 0 1 1 0-6.5Z"
    "M12 10.25a1.75 1.75 0 1 0 0 3.5a1.75 1.75 0 1 0 0-3.5Z";

// Columns
inline constexpr const char* kColumns =
    "M4.75 4A2.25 2.25 0 0 0 2.5 6.25v11.5A2.25 2.25 0 0 0 4.75 20h14.5a2.25 2.25 0 0 0 2.25-2.25V6.25A2.25 2.25 0 0 0 19.25 4H4.75ZM4 6.25c0-.41.34-.75.75-.75H8.5v13H4.75a.75.75 0 0 1-.75-.75V6.25ZM10 5.5h4v13h-4v-13Zm5.5 0h3.75c.41 0 .75.34.75.75v11.5c0 .41-.34.75-.75.75H15.5v-13Z";

// View mode / Layout
inline constexpr const char* kViewMode =
    "M4 3h6a1 1 0 0 1 1 1v6a1 1 0 0 1-1 1h-6a1 1 0 0 1-1-1v-6a1 1 0 0 1 1-1ZM4.5 4.5v5h5v-5Z"
    "M14 3h6a1 1 0 0 1 1 1v6a1 1 0 0 1-1 1h-6a1 1 0 0 1-1-1v-6a1 1 0 0 1 1-1ZM14.5 4.5v5h5v-5Z"
    "M4 13h6a1 1 0 0 1 1 1v6a1 1 0 0 1-1 1h-6a1 1 0 0 1-1-1v-6a1 1 0 0 1 1-1ZM4.5 14.5v5h5v-5Z"
    "M14 13h6a1 1 0 0 1 1 1v6a1 1 0 0 1-1 1h-6a1 1 0 0 1-1-1v-6a1 1 0 0 1 1-1ZM14.5 14.5v5h5v-5Z";

// Grouped by app (Apps list / stacked app groups)
inline constexpr const char* kViewGrouped =
    "M4.25 4A1.75 1.75 0 0 0 2.5 5.75v3.5c0 .97.78 1.75 1.75 1.75h3.5c.97 0 1.75-.78 1.75-1.75v-3.5A1.75 1.75 0 0 0 7.75 4h-3.5ZM4 5.75a.25.25 0 0 1 .25-.25h3.5a.25.25 0 0 1 .25.25v3.5a.25.25 0 0 1-.25.25h-3.5A.25.25 0 0 1 4 9.25v-3.5Zm7.75-.25a.75.75 0 0 0 0 1.5h9a.75.75 0 0 0 0-1.5h-9Zm0 3a.75.75 0 0 0 0 1.5h6a.75.75 0 0 0 0-1.5h-6ZM4.25 13a1.75 1.75 0 0 0-1.75 1.75v3.5c0 .97.78 1.75 1.75 1.75h3.5c.97 0 1.75-.78 1.75-1.75v-3.5A1.75 1.75 0 0 0 7.75 13h-3.5ZM4 14.75a.25.25 0 0 1 .25-.25h3.5a.25.25 0 0 1 .25.25v3.5a.25.25 0 0 1-.25.25h-3.5a.25.25 0 0 1-.25-.25v-3.5Zm7.75-.25a.75.75 0 0 0 0 1.5h9a.75.75 0 0 0 0-1.5h-9Zm0 3a.75.75 0 0 0 0 1.5h6a.75.75 0 0 0 0-1.5h-6Z";

// Pick window / Crosshair target
inline constexpr const char* kPickWindow =
    "M12 2.25a.75.75 0 0 1 .75.75v1.54a7.5 7.5 0 0 1 6.71 6.71H21a.75.75 0 0 1 0 1.5h-1.54a7.5 7.5 0 0 1-6.71 6.71V21a.75.75 0 0 1-1.5 0v-1.54a7.5 7.5 0 0 1-6.71-6.71H3a.75.75 0 0 1 0-1.5h1.54a7.5 7.5 0 0 1 6.71-6.71V3a.75.75 0 0 1 .75-.75ZM12 6a6 6 0 1 0 0 12 6 6 0 0 0 0-12Zm0 4a2 2 0 1 1 0 4 2 2 0 0 1 0-4Z";

// Hide system processes (eye-off 24x24 Fluent 2 icon)
inline constexpr const char* kHideSystem =
    "M2.22 2.22a.75.75 0 0 1 1.06 0l18.5 18.5a.75.75 0 1 1-1.06 1.06l-3.04-3.04A10.7 10.7 0 0 1 12 20.25c-4.7 0-8.68-3.06-10.17-7.31a2.75 2.75 0 0 1 0-1.88 10.97 10.97 0 0 1 3.79-5.16L2.22 3.28a.75.75 0 0 1 0-1.06Zm4.47 4.47a9.47 9.47 0 0 0-3.44 4.85 1.25 1.25 0 0 0 0 .92c1.29 3.69 4.74 6.29 8.75 6.29 1.66 0 3.22-.44 4.58-1.22l-2.06-2.06a4.5 4.5 0 0 1-5.99-5.99L6.69 6.69Zm3.34 3.34a3 3 0 0 0 3.94 3.94l-3.94-3.94Zm1.97-6.28c4.7 0 8.68 3.06 10.17 7.31a2.75 2.75 0 0 1 0 1.88 10.9 10.9 0 0 1-2.29 3.84l-1.07-1.07a9.43 9.43 0 0 0 1.94-3.25 1.25 1.25 0 0 0 0-.92c-1.29-3.69-4.74-6.29-8.75-6.29-1.08 0-2.12.19-3.09.54L7.7 4.58A10.75 10.75 0 0 1 12 3.75Zm0 3.75a4.5 4.5 0 0 1 4.46 5.13l-1.57-1.57a3 3 0 0 0-3.95-3.95L9.37 7.54A4.48 4.48 0 0 1 12 7.5Z";

// Chart / Graph summary
inline constexpr const char* kChart =
    "M3.75 4.5a.75.75 0 0 1 .75.75V18h15.25a.75.75 0 0 1 0 1.5H3.75A.75.75 0 0 1 3 18.75V5.25a.75.75 0 0 1 .75-.75Zm15.53 3.22a.75.75 0 0 1 0 1.06l-4.5 4.5a.75.75 0 0 1-1.06 0L11 10.56l-3.22 3.22a.75.75 0 0 1-1.06-1.06l3.75-3.75a.75.75 0 0 1 1.06 0l2.72 2.72 3.97-3.97a.75.75 0 0 1 1.06 0Z";

// Resource Monitor
inline constexpr const char* kMonitor =
    "M4.25 4A2.25 2.25 0 0 0 2 6.25v9.5A2.25 2.25 0 0 0 4.25 18h7v1.5H8.5a.75.75 0 0 0 0 1.5h7a.75.75 0 0 0 0-1.5h-2.75V18h7A2.25 2.25 0 0 0 22 15.75v-9.5A2.25 2.25 0 0 0 19.75 4H4.25ZM3.5 6.25c0-.41.34-.75.75-.75h15.5c.41 0 .75.34.75.75v9.5c0 .41-.34.75-.75.75H4.25a.75.75 0 0 1-.75-.75v-9.5Z";

// Update speed / Timer
inline constexpr const char* kSpeed =
    "M12 2.5a9.5 9.5 0 1 0 0 19 9.5 9.5 0 0 0 0-19ZM4 12a8 8 0 1 1 16 0 8 8 0 0 1-16 0Zm8-5.25a.75.75 0 0 1 .75.75v4.19l2.78 2.78a.75.75 0 1 1-1.06 1.06l-3-3a.75.75 0 0 1-.22-.53V7.5a.75.75 0 0 1 .75-.75Z";

} // namespace menu_icons

class RenderPositionContextMenuArea : public ktui::RenderBox {
public:
    using Builder = std::function<std::vector<ktui::MenuFlyoutItem>(ktui::PointF)>;

    RenderPositionContextMenuArea() {
        on_pointer_down = [this](ktui::PointerEvent& e) {
            if (e.button != ktui::PointerButton::Secondary || !m_builder) return;
            std::vector<ktui::MenuFlyoutItem> resolved = m_builder(e.local_position);
            if (resolved.empty()) return;
            ktui::Window* win = ktui::Window::active_window();
            ktui::Vec2 win_pos = e.position;
            if (win) win_pos.y += win->titlebar_height();
            m_popup.close();
            auto alive = alive_token();
            uint64_t id = ktui::MenuFlyout::show_at(
                std::move(resolved), win_pos,
                [this, alive]() {
                    if (alive.expired()) return;
                    m_popup.reset_tracking();
                },
                nullptr, nullptr, m_popup_mode);
            if (id != 0 && win) {
                m_popup.attach_external(win, id);
            }
            e.stop_propagation();
        };
    }

    ~RenderPositionContextMenuArea() override {
        invalidate_alive_token();
        m_popup.close();
    }

    void on_unmounted() override {
        m_popup.close();
        ktui::RenderBox::on_unmounted();
    }

    ktui::InputMessageResult handle_input_message(const ktui::InputMessage& msg) override {
        switch (msg.kind) {
            case ktui::InputMessageKind::Pointer:    return route_pointer_input(msg);
            case ktui::InputMessageKind::Keyboard:   return route_keyboard_input(msg);
            case ktui::InputMessageKind::TextInput:  return route_text_input(msg);
            case ktui::InputMessageKind::Focus:      return route_focus_input(msg);
            case ktui::InputMessageKind::Semantics:  return route_semantics_input(msg);
            case ktui::InputMessageKind::SystemBack: return route_system_back_input(msg);
            case ktui::InputMessageKind::DragDrop:   return route_drag_drop_input(msg);
        }
        return ktui::InputMessageResult::Ignored;
    }

    void set_builder(Builder builder) { m_builder = std::move(builder); }

    void set_child_box(std::shared_ptr<ktui::RenderBox> child) {
        if (m_child_box == child) return;
        if (m_child_box) remove_child(m_child_box.get());
        m_child_box = std::move(child);
        if (m_child_box) append_child(m_child_box.get());
        mark_needs_layout();
    }

    [[nodiscard]] const std::shared_ptr<ktui::RenderBox>& child_box() const noexcept { return m_child_box; }

    void perform_layout() override {
        if (m_child_box) {
            m_child_box->layout(m_constraints, true);
            m_child_box->set_offset(ktui::Vec2{0.0f, 0.0f});
            set_size(m_child_box->size());
        } else {
            set_size(m_constraints.constrain(ktui::Vec2{0.0f, 0.0f}));
        }
    }

    void paint(ktui::PaintContext& ctx) override {
        if (m_child_box) m_child_box->paint(ctx);
    }

private:
    Builder m_builder;
    std::shared_ptr<ktui::RenderBox> m_child_box;
    ktui::PopupHandle m_popup;
    ktui::PopupPresentationMode m_popup_mode{ktui::PopupPresentationMode::Auto};
};

class PositionContextMenuArea : public ktui::Widget {
public:
    explicit PositionContextMenuArea(ktui::WidgetPtr child) : m_child(std::move(child)) {}

    PositionContextMenuArea& items_builder(RenderPositionContextMenuArea::Builder builder) {
        m_builder = std::move(builder);
        return *this;
    }

    std::shared_ptr<ktui::RenderBox> create_render_node() override {
        auto node = std::make_shared<RenderPositionContextMenuArea>();
        node->set_builder(m_builder);
        if (m_child) {
            auto cb = m_child->create_render_node();
            m_child->set_render_node(cb);
            node->set_child_box(std::move(cb));
        }
        apply_bindings(node);
        return node;
    }

    void update_render_node(std::shared_ptr<ktui::RenderBox> node) override {
        if (node) {
            auto area = std::static_pointer_cast<RenderPositionContextMenuArea>(node);
            area->set_builder(m_builder);
            if (m_child) {
                if (area->child_box()) m_child->update_render_node(area->child_box());
                else {
                    auto cb = m_child->create_render_node();
                    m_child->set_render_node(cb);
                    area->set_child_box(std::move(cb));
                }
            } else if (area->child_box()) {
                area->set_child_box(nullptr);
            }
        }
        apply_bindings(node);
    }

private:
    ktui::WidgetPtr m_child;
    RenderPositionContextMenuArea::Builder m_builder;
};

} // namespace ktm::ui
