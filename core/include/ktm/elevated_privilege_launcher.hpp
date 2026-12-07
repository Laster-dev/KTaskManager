#pragma once

#include "ktm/controllers.hpp"

#include <string>

namespace ktm {

// ICMLuaUtil (CMSTPLUA) based elevated privilege launcher.
//
// The launcher uses the documented "Elevation:Administrator!new:" COM moniker to
// obtain an auto-elevated ICMLuaUtil object and calls ShellExec to start a process
// as Administrator without an interactive UAC prompt. Before the COM activation
// the current process PEB is temporarily masqueraded as explorer.exe, and it is
// always restored by an RAII guard before the function returns.
//
// SYSTEM / TrustedInstaller cannot be reached directly from a medium-integrity
// ICMLuaUtil call, so those levels use a two-stage relay: an elevated copy of this
// executable is started with a hidden switch and performs the existing winlogon /
// TrustedInstaller token launch from inside the already-elevated helper process.
class ElevatedPrivilegeLauncher {
public:
    // Installs the built-in CMSTPLUA launcher into SystemController.
    // Safe to call more than once.
    static void install() noexcept;

    // Removes the launcher previously installed by install().
    static void uninstall() noexcept;

    // Handles the hidden elevated-helper invocation. Call at the very beginning
    // of main(); returns true (and exits the process) when the command line is a
    // SYSTEM / TrustedInstaller relay request.
    static bool handle_elevated_helper(int argc, char** argv);

    // Matches SystemController::ElevatedPrivilegeLauncher.
    static Status launch(
        const std::wstring& file,
        const std::wstring& args,
        RunPrivilegeLevel level);
};

} // namespace ktm
