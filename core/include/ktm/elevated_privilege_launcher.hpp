#pragma once

#include "ktm/controllers.hpp"

#include <string>

namespace ktm {

// ICMLuaUtil (CMSTPLUA) based elevated privilege launcher.
//
// The launcher uses the documented "Elevation:Administrator!new:" COM moniker to
// obtain an auto-elevated ICMLuaUtil object and calls ShellExec to start a process
// as Administrator without an interactive UAC prompt. Before any COM work the
// process PEB is masqueraded as explorer.exe exactly like the reference exploit;
// the disguise is deliberately permanent because the COM activation runs in a
// short-lived, disposable bootstrap process that exits immediately afterwards.
//
// Stability note (Windows 11 24H2+/26H2): the CMSTPLUA moniker is still present
// and still auto-elevates, but calling it from a long-lived process that has
// already initialised Shell / D3D / TaskScheduler COM often produces a UAC
// prompt. Calling it from a fresh, clean process at startup is reliable. Hence
// the launcher is installed in two modes:
//
//   install()            - normal UI process. The registered callback does NOT
//                          call CMSTPLUA itself; it spawns a clean child process
//                          with --ktm-elevate-bootstrap and returns.
//   install_bootstrap()  - called only inside that child. Registers the real
//                          CMSTPLUA callback, so COM activation happens in a
//                          pristine process before any UI/Shell initialisation.
//
// SYSTEM / TrustedInstaller cannot be reached directly from a medium-integrity
// ICMLuaUtil call, so those levels use a two-stage relay: an elevated copy of this
// executable is started with a hidden switch and performs the existing winlogon /
// TrustedInstaller token launch from inside the already-elevated helper process.
class ElevatedPrivilegeLauncher {
public:
    // Installs the bootstrap-spawning launcher into SystemController (normal
    // process). Safe to call more than once.
    static void install() noexcept;

    // Installs the real CMSTPLUA launcher. Only for the bootstrap child.
    static void install_bootstrap() noexcept;

    // Removes the launcher previously installed.
    static void uninstall() noexcept;

    // Handles the hidden elevated-helper invocation. Call at the very beginning
    // of main(); returns true (and exits the process) when the command line is a
    // SYSTEM / TrustedInstaller relay request.
    static bool handle_elevated_helper(int argc, char** argv);

    // Handles the clean bootstrap invocation. Call at the very beginning of
    // main(), before COM/UI initialisation. Returns true when this process is a
    // bootstrap child; the caller should exit once it returns.
    static bool handle_bootstrap(int argc, char** argv);

    // Matches SystemController::ElevatedPrivilegeLauncher.
    static Status launch(
        const std::wstring& file,
        const std::wstring& args,
        RunPrivilegeLevel level);
};

} // namespace ktm
