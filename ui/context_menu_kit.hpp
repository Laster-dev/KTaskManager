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
    "M7.5 4.9a1.25 1.25 0 0 1 1.88-1.08l10.2 6.1a1.25 1.25 0 0 1 0 2.16l-10.2 6.1A1.25 1.25 0 0 1 7.5 17.1V4.9Zm1.5.44v11.32L18.47 11 9 5.34Z";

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
    "M15.78 4.22a4.5 4.5 0 0 1 0 6.36l-2.12 2.12a.75.75 0 1 1-1.06-1.06l2.12-2.12a3 3 0 1 0-4.24-4.24L8.36 7.4a.75.75 0 1 1-1.06-1.06l2.12-2.12a4.5 4.5 0 0 1 6.36 0Zm-4.38 8.42a.75.75 0 0 1 0 1.06l-2.12 2.12a3 3 0 1 0 4.24 4.24l2.12-2.12a.75.75 0 1 1 1.06 1.06l-2.12 2.12a4.5 4.5 0 1 1-6.36-6.36l2.12-2.12a.75.75 0 0 1 1.06 0ZM4.22 4.22a.75.75 0 0 1 1.06 0l14.5 14.5a.75.75 0 1 1-1.06 1.06l-14.5-14.5a.75.75 0 0 1 0-1.06Z";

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
    "M9.75 7.5a4.5 4.5 0 0 0 0 9h2a.75.75 0 0 0 0-1.5h-2a3 3 0 1 1 0-6h2a.75.75 0 0 0 0-1.5h-2Zm4.5 0a.75.75 0 0 0 0 1.5h2a3 3 0 1 1 0 6h-2a.75.75 0 0 0 0 1.5h2a4.5 4.5 0 1 0 0-9h-2Zm-5.5 4.5a.75.75 0 0 1 .75-.75h5a.75.75 0 0 1 0 1.5h-5a.75.75 0 0 1-.75-.75Z";

// Priority / Gauge / Sliders
inline constexpr const char* kPriority =
    "M4.75 6.5a.75.75 0 0 1 .75-.75h4.6a2.5 2.5 0 0 1 4.8 0h3.6a.75.75 0 0 1 0 1.5h-3.6a2.5 2.5 0 0 1-4.8 0H5.5a.75.75 0 0 1-.75-.75ZM12.5 5.5a1 1 0 1 0 0 2 1 1 0 0 0 0-2ZM4.75 12a.75.75 0 0 1 .75-.75h1.6a2.5 2.5 0 0 1 4.8 0h6.6a.75.75 0 0 1 0 1.5h-6.6a2.5 2.5 0 0 1-4.8 0H5.5a.75.75 0 0 1-.75-.75ZM9.5 11a1 1 0 1 0 0 2 1 1 0 0 0 0-2Zm-4.75 6.5a.75.75 0 0 1 .75-.75h7.6a2.5 2.5 0 0 1 4.8 0h.6a.75.75 0 0 1 0 1.5h-.6a2.5 2.5 0 0 1-4.8 0H5.5a.75.75 0 0 1-.75-.75ZM15.5 16.5a1 1 0 1 0 0 2 1 1 0 0 0 0-2Z";

// CPU / Affinity / Chip
inline constexpr const char* kChip =
    "M8.5 3.25a.75.75 0 0 1 1.5 0V5h4V3.25a.75.75 0 0 1 1.5 0V5h.75A2.75 2.75 0 0 1 19 7.75v.75h1.75a.75.75 0 0 1 0 1.5H19v4h1.75a.75.75 0 0 1 0 1.5H19v.75A2.75 2.75 0 0 1 16.25 19h-.75v1.75a.75.75 0 0 1-1.5 0V19h-4v1.75a.75.75 0 0 1-1.5 0V19h-.75A2.75 2.75 0 0 1 5 16.25v-.75H3.25a.75.75 0 0 1 0-1.5H5v-4H3.25a.75.75 0 0 1 0-1.5H5v-.75A2.75 2.75 0 0 1 7.75 5h.75V3.25Zm-.75 3.25c-.69 0-1.25.56-1.25 1.25v8.5c0 .69.56 1.25 1.25 1.25h8.5c.69 0 1.25-.56 1.25-1.25v-8.5c0-.69-.56-1.25-1.25-1.25h-8.5ZM9.75 9h4.5a.75.75 0 0 1 .75.75v4.5a.75.75 0 0 1-.75.75h-4.5a.75.75 0 0 1-.75-.75v-4.5A.75.75 0 0 1 9.75 9Zm.75 1.5v3h3v-3h-3Z";

// Services / Gear
inline constexpr const char* kServices =
    "M12 8.5a3.5 3.5 0 1 0 0 7 3.5 3.5 0 0 0 0-7ZM10 12a2 2 0 1 1 4 0 2 2 0 0 1-4 0Zm2-9a1.5 1.5 0 0 1 1.48 1.26l.2 1.24c.54.15 1.06.36 1.54.64l1.02-.73a1.5 1.5 0 0 1 1.94.16l1.25 1.25a1.5 1.5 0 0 1 .16 1.94l-.73 1.02c.28.48.49 1 .64 1.54l1.24.2A1.5 1.5 0 0 1 21 12v1.77a1.5 1.5 0 0 1-1.26 1.48l-1.24.2a6.9 6.9 0 0 1-.64 1.54l.73 1.02a1.5 1.5 0 0 1-.16 1.94l-1.25 1.25a1.5 1.5 0 0 1-1.94.16l-1.02-.73c-.48.28-1 .49-1.54.64l-.2 1.24A1.5 1.5 0 0 1 12 21h-1.77a1.5 1.5 0 0 1-1.48-1.26l-.2-1.24a6.9 6.9 0 0 1-1.54-.64l-1.02.73a1.5 1.5 0 0 1-1.94-.16l-1.25-1.25a1.5 1.5 0 0 1-.16-1.94l.73-1.02a6.9 6.9 0 0 1-.64-1.54l-1.24-.2A1.5 1.5 0 0 1 3 12v-1.77a1.5 1.5 0 0 1 1.26-1.48l1.24-.2c.15-.54.36-1.06.64-1.54l-.73-1.02a1.5 1.5 0 0 1 .16-1.94l1.25-1.25a1.5 1.5 0 0 1 1.94-.16l1.02.73c.48-.28 1-.49 1.54-.64l.2-1.24A1.5 1.5 0 0 1 12 3Z";

// Columns
inline constexpr const char* kColumns =
    "M4.75 4A2.25 2.25 0 0 0 2.5 6.25v11.5A2.25 2.25 0 0 0 4.75 20h14.5a2.25 2.25 0 0 0 2.25-2.25V6.25A2.25 2.25 0 0 0 19.25 4H4.75ZM4 6.25c0-.41.34-.75.75-.75H8.5v13H4.75a.75.75 0 0 1-.75-.75V6.25ZM10 5.5h4v13h-4v-13Zm5.5 0h3.75c.41 0 .75.34.75.75v11.5c0 .41-.34.75-.75.75H15.5v-13Z";

// View mode / Layout
inline constexpr const char* kViewMode =
    "M4.5 4.5h6a1 1 0 0 1 1 1v6a1 1 0 0 1-1 1h-6a1 1 0 0 1-1-1v-6a1 1 0 0 1 1-1ZM5 6v5h5V6H5Zm8.5-1.5h6a1 1 0 0 1 1 1v6a1 1 0 0 1-1 1h-6a1 1 0 0 1-1-1v-6a1 1 0 0 1 1-1ZM14 6v5h5V6h-5ZM4.5 13.5h6a1 1 0 0 1 1 1v5a1 1 0 0 1-1 1h-6a1 1 0 0 1-1-1v-5a1 1 0 0 1 1-1ZM5 15v4h5v-4H5Zm8.5-1.5h6a1 1 0 0 1 1 1v5a1 1 0 0 1-1 1h-6a1 1 0 0 1-1-1v-5a1 1 0 0 1 1-1ZM14 15v4h5v-4h-5Z";

// Chart / Graph summary
inline constexpr const char* kChart =
    "M3.75 4.5a.75.75 0 0 1 .75.75V18h15.25a.75.75 0 0 1 0 1.5H3.75A.75.75 0 0 1 3 18.75V5.25a.75.75 0 0 1 .75-.75Zm15.53 3.22a.75.75 0 0 1 0 1.06l-4.5 4.5a.75.75 0 0 1-1.06 0L11 10.56l-3.22 3.22a.75.75 0 0 1-1.06-1.06l3.75-3.75a.75.75 0 0 1 1.06 0l2.72 2.72 3.97-3.97a.75.75 0 0 1 1.06 0Z";

// Resource Monitor
inline constexpr const char* kMonitor =
    "M4.25 4A2.25 2.25 0 0 0 2 6.25v9.5A2.25 2.25 0 0 0 4.25 18h7v1.5H8.5a.75.75 0 0 0 0 1.5h7a.75.75 0 0 0 0-1.5h-2.75V18h7A2.25 2.25 0 0 0 22 15.75v-9.5A2.25 2.25 0 0 0 19.75 4H4.25ZM3.5 6.25c0-.41.34-.75.75-.75h15.5c.41 0 .75.34.75.75v9.5c0 .41-.34.75-.75.75H4.25a.75.75 0 0 1-.75-.75v-9.5Z";

} // namespace menu_icons

inline void dismiss_context_menu() {
    if (auto* w = ktui::Window::active_window()) {
        w->dismiss_all_overlays();
    }
}

struct MenuQuickAction {
    std::string label;
    const char* svg_path{""};
    std::function<void()> on_click;
    bool disabled{false};
    bool danger{false};
    bool active{false};
};

// Win11 24H2-style borderless top quick-action bar (icon on top, concise label below).
// Zero nested borders: buttons are Subtle & transparent at rest, soft rounded fill on hover.
inline ktui::MenuFlyoutItem make_action_tile_bar(std::vector<MenuQuickAction> actions, float bar_height = 44.0f) {
    const auto& theme = ktui::ThemeContext::current();
    const bool dark = theme.is_dark;
    const ktui::Color danger_fg = dark
        ? ktui::Color{1.0f, 0.56f, 0.52f, 0.96f}
        : ktui::Color{0.77f, 0.17f, 0.11f, 0.96f};
    const ktui::Color danger_hover = dark
        ? ktui::Color{0.91f, 0.24f, 0.24f, 0.16f}
        : ktui::Color{0.77f, 0.17f, 0.11f, 0.10f};
    const ktui::Color danger_active = dark
        ? ktui::Color{0.91f, 0.24f, 0.24f, 0.24f}
        : ktui::Color{0.77f, 0.17f, 0.11f, 0.16f};
    const ktui::Color active_bg = dark
        ? ktui::Color{theme.colors.primary.r, theme.colors.primary.g, theme.colors.primary.b, 0.18f}
        : ktui::Color{theme.colors.primary.r, theme.colors.primary.g, theme.colors.primary.b, 0.12f};

    std::vector<ktui::WidgetPtr> children;
    children.reserve(actions.size());
    const float btn_h = bar_height - 4.0f;

    for (auto& act : actions) {
        auto fn = std::move(act.on_click);
        auto btn = ktui::Button(act.label)
            .variant(ktui::ButtonVariant::Subtle)
            .border_width(0.0f)
            .corner_radius(4.0f)
            .height(btn_h)
            .font_size(11.5f)
            .padding(3.0f, 10.0f)
            .icon_placement(ktui::ButtonIconPlacement::Top)
            .image_size(15.0f)
            .icon_gap(3.0f)
            .enable_ripple(false)
            .pointer_reveal(false)
            .focusable(false)
            .disabled(act.disabled)
            .on_click([fn = std::move(fn)]() {
                dismiss_context_menu();
                if (fn) fn();
            });
        if (act.svg_path && act.svg_path[0] != '\0') {
            btn.svg_path(act.svg_path);
        }
        if (!act.disabled) {
            if (act.danger) {
                btn.text_color(danger_fg)
                   .hover_color(danger_hover)
                   .active_color(danger_active);
            } else if (act.active) {
                btn.text_color(theme.colors.primary)
                   .background_color(active_bg);
            }
        }
        children.push_back(std::move(btn));
    }

    auto row = ktui::HStack(std::move(children))
        .justify(ktui::JustifyContent::SpaceEvenly)
        .spacing(2.0f)
        .align_items(ktui::AlignItems::Center);
    return ktui::MenuFlyoutItem::widget(std::move(row), bar_height);
}

// Compact single-row borderless horizontal action bar (leading icon + label).
// Ideal for 2-3 paired commands (e.g. "选择列... | 恢复默认列", "总体利用率 | 逻辑处理器").
inline ktui::MenuFlyoutItem make_inline_action_row(std::vector<MenuQuickAction> actions, float row_height = 30.0f) {
    const auto& theme = ktui::ThemeContext::current();
    const bool dark = theme.is_dark;
    const ktui::Color danger_fg = dark
        ? ktui::Color{1.0f, 0.56f, 0.52f, 0.96f}
        : ktui::Color{0.77f, 0.17f, 0.11f, 0.96f};
    const ktui::Color danger_hover = dark
        ? ktui::Color{0.91f, 0.24f, 0.24f, 0.16f}
        : ktui::Color{0.77f, 0.17f, 0.11f, 0.10f};
    const ktui::Color active_bg = dark
        ? ktui::Color{theme.colors.primary.r, theme.colors.primary.g, theme.colors.primary.b, 0.18f}
        : ktui::Color{theme.colors.primary.r, theme.colors.primary.g, theme.colors.primary.b, 0.12f};

    std::vector<ktui::WidgetPtr> children;
    children.reserve(actions.size());
    const float btn_h = row_height - 4.0f;

    for (auto& act : actions) {
        auto fn = std::move(act.on_click);
        auto btn = ktui::Button(act.label)
            .variant(ktui::ButtonVariant::Subtle)
            .border_width(0.0f)
            .corner_radius(4.0f)
            .height(btn_h)
            .font_size(12.5f)
            .padding(2.0f, 10.0f)
            .icon_placement(ktui::ButtonIconPlacement::Leading)
            .image_size(14.0f)
            .icon_gap(5.0f)
            .enable_ripple(false)
            .pointer_reveal(false)
            .focusable(false)
            .disabled(act.disabled)
            .on_click([fn = std::move(fn)]() {
                dismiss_context_menu();
                if (fn) fn();
            });
        if (act.svg_path && act.svg_path[0] != '\0') {
            btn.svg_path(act.svg_path);
        }
        if (!act.disabled) {
            if (act.danger) {
                btn.text_color(danger_fg).hover_color(danger_hover);
            } else if (act.active) {
                btn.text_color(theme.colors.primary).background_color(active_bg);
            }
        }
        children.push_back(std::move(btn));
    }

    auto row = ktui::HStack(std::move(children))
        .justify(ktui::JustifyContent::SpaceEvenly)
        .spacing(2.0f)
        .align_items(ktui::AlignItems::Center);
    return ktui::MenuFlyoutItem::widget(std::move(row), row_height);
}

// Compact single-row borderless mode / speed selector (text-only Subtle buttons, soft accent on active).
inline ktui::MenuFlyoutItem make_compact_choice_row(std::vector<MenuQuickAction> choices, float row_height = 28.0f) {
    const auto& theme = ktui::ThemeContext::current();
    const bool dark = theme.is_dark;
    const ktui::Color active_bg = dark
        ? ktui::Color{theme.colors.primary.r, theme.colors.primary.g, theme.colors.primary.b, 0.18f}
        : ktui::Color{theme.colors.primary.r, theme.colors.primary.g, theme.colors.primary.b, 0.12f};

    std::vector<ktui::WidgetPtr> children;
    children.reserve(choices.size());
    const float btn_h = row_height - 4.0f;

    for (auto& ch : choices) {
        auto fn = std::move(ch.on_click);
        auto btn = ktui::Button(ch.label)
            .variant(ktui::ButtonVariant::Subtle)
            .border_width(0.0f)
            .corner_radius(4.0f)
            .height(btn_h)
            .font_size(12.0f)
            .padding(2.0f, 10.0f)
            .enable_ripple(false)
            .pointer_reveal(false)
            .focusable(false)
            .disabled(ch.disabled)
            .on_click([fn = std::move(fn)]() {
                dismiss_context_menu();
                if (fn) fn();
            });
        if (!ch.disabled) {
            if (ch.active) {
                btn.text_color(theme.colors.primary).background_color(active_bg);
            } else {
                btn.text_color(theme.colors.text_secondary);
            }
        }
        children.push_back(std::move(btn));
    }

    auto row = ktui::HStack(std::move(children))
        .justify(ktui::JustifyContent::SpaceEvenly)
        .spacing(2.0f)
        .align_items(ktui::AlignItems::Center);
    return ktui::MenuFlyoutItem::widget(std::move(row), row_height);
}

} // namespace ktm::ui
