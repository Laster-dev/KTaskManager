#include "test_harness.hpp"

#include "ktm/controllers.hpp"
#include "ktm/win_utils.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <Windows.h>

using namespace ktm;

static void test_guard_invalid_arguments() {
    auto st0 = ProcessController::terminate_process(0);
    KTM_EXPECT_FALSE(st0.ok());
    KTM_EXPECT_EQ(st0.code, ErrorCode::InvalidArgument);

    auto st4 = ProcessController::terminate_process(4);
    KTM_EXPECT_FALSE(st4.ok());
    KTM_EXPECT_EQ(st4.code, ErrorCode::InvalidArgument);

    auto aff = ProcessController::set_affinity(::GetCurrentProcessId(), 0);
    KTM_EXPECT_FALSE(aff.ok());
    KTM_EXPECT_EQ(aff.code, ErrorCode::InvalidArgument);
}

static void test_sandbox_child_process_controls() {
    // Launch a harmless temporary child process that waits ~30 seconds
    wchar_t cmd_line[] = L"cmd.exe /c ping -n 30 127.0.0.1 >nul";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    BOOL created = ::CreateProcessW(
        nullptr, cmd_line, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    KTM_EXPECT_TRUE(created != FALSE);
    if (!created) {
        return;
    }

    win::UniqueHandle hproc(pi.hProcess);
    win::UniqueHandle hthread(pi.hThread);
    const uint32_t child_pid = pi.dwProcessId;
    ::Sleep(150); // Allow process initialization

    // 1. Priority get/set
    auto orig_prio = ProcessController::get_priority(child_pid);
    KTM_EXPECT_TRUE(orig_prio.ok());

    KTM_EXPECT_TRUE(ProcessController::set_priority(child_pid, ProcessPriority::BelowNormal).ok());
    auto after_prio = ProcessController::get_priority(child_pid);
    KTM_EXPECT_TRUE(after_prio.ok());
    KTM_EXPECT_EQ(after_prio.value, ProcessPriority::BelowNormal);

    KTM_EXPECT_TRUE(ProcessController::set_priority(child_pid, ProcessPriority::Normal).ok());

    // 2. Affinity get/set
    auto orig_aff = ProcessController::get_affinity(child_pid);
    KTM_EXPECT_TRUE(orig_aff.ok());
    KTM_EXPECT_GE(orig_aff.value.system_mask, 1ULL);

    KTM_EXPECT_TRUE(ProcessController::set_affinity(child_pid, 1ULL).ok());
    auto after_aff = ProcessController::get_affinity(child_pid);
    KTM_EXPECT_TRUE(after_aff.ok());
    KTM_EXPECT_EQ(after_aff.value.process_mask, 1ULL);

    KTM_EXPECT_TRUE(ProcessController::set_affinity(child_pid, orig_aff.value.process_mask).ok());

    // 3. Efficiency mode toggle
    auto eff_on = ProcessController::set_efficiency_mode(child_pid, true);
    KTM_EXPECT_TRUE(eff_on.ok());
    auto eff_state = ProcessController::get_efficiency_mode(child_pid);
    KTM_EXPECT_TRUE(eff_state.ok());
    KTM_EXPECT_TRUE(eff_state.value);

    KTM_EXPECT_TRUE(ProcessController::set_efficiency_mode(child_pid, false).ok());
    auto eff_off = ProcessController::get_efficiency_mode(child_pid);
    KTM_EXPECT_TRUE(eff_off.ok());
    KTM_EXPECT_FALSE(eff_off.value);

    // 4. Wait Chain Analysis
    auto wct = ProcessController::analyze_wait_chain(child_pid);
    KTM_EXPECT_TRUE(wct.ok());
    KTM_EXPECT_GE(wct.value.size(), 1u);

    // 5. MiniDump creation & header verification
    wchar_t temp_dir[MAX_PATH]{};
    ::GetTempPathW(MAX_PATH, temp_dir);
    std::wstring wdump = std::wstring(temp_dir) + L"ktm_sandbox_test_" + std::to_wstring(child_pid) + L".dmp";
    std::string dump_path = win::wide_to_utf8(wdump);

    auto dump_st = ProcessController::create_memory_dump(child_pid, dump_path, false);
    KTM_EXPECT_TRUE(dump_st.ok());
    if (dump_st.ok()) {
        FILE* f = ::_wfopen(wdump.c_str(), L"rb");
        KTM_EXPECT_TRUE(f != nullptr);
        if (f) {
            char magic[4]{};
            std::size_t n = std::fread(magic, 1, 4, f);
            std::fclose(f);
            KTM_EXPECT_EQ(n, 4u);
            KTM_EXPECT_EQ(std::memcmp(magic, "MDMP", 4), 0);
        }
        ::DeleteFileW(wdump.c_str());
    }

    // 6. Suspend & Resume process
    auto susp_st = ProcessController::suspend_process(child_pid);
    KTM_EXPECT_TRUE(susp_st.ok());
    auto res_st = ProcessController::resume_process(child_pid);
    KTM_EXPECT_TRUE(res_st.ok());

    // 7. Terminate process tree & confirm exit
    auto term_st = ProcessController::terminate_process_tree(child_pid);
    KTM_EXPECT_TRUE(term_st.ok());
    DWORD wait_rc = ::WaitForSingleObject(hproc.get(), 3000);
    KTM_EXPECT_EQ(wait_rc, WAIT_OBJECT_0);
}

static void test_restart_sandbox_process() {
    wchar_t cmd_line[] = L"cmd.exe /c ping -n 20 127.0.0.1 >nul";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    BOOL created = ::CreateProcessW(
        nullptr, cmd_line, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    KTM_EXPECT_TRUE(created != FALSE);
    if (!created) return;

    const uint32_t old_pid = pi.dwProcessId;
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    ::Sleep(100);

    auto restart_res = ProcessController::restart_process(old_pid);
    KTM_EXPECT_TRUE(restart_res.ok());
    if (restart_res.ok()) {
        KTM_EXPECT_NE(restart_res.value, old_pid);
        KTM_EXPECT_NE(restart_res.value, 0u);
        // Clean up restarted process immediately
        KTM_EXPECT_TRUE(ProcessController::terminate_process(restart_res.value).ok());
    }
}

static void test_privilege_launcher_hook() {
    auto empty_st = SystemController::run_new_task("", {}, RunPrivilegeLevel::TrustedInstaller);
    KTM_EXPECT_FALSE(empty_st.ok());
    KTM_EXPECT_EQ(empty_st.code, ErrorCode::InvalidArgument);

    if (!SystemController::is_elevated()) {
        auto deny_sys = SystemController::run_new_task("cmd.exe", {}, RunPrivilegeLevel::System);
        KTM_EXPECT_FALSE(deny_sys.ok());
        KTM_EXPECT_EQ(deny_sys.code, ErrorCode::AccessDenied);

        auto deny_ti = SystemController::run_new_task("cmd.exe", {}, RunPrivilegeLevel::TrustedInstaller);
        KTM_EXPECT_FALSE(deny_ti.ok());
        KTM_EXPECT_EQ(deny_ti.code, ErrorCode::AccessDenied);
    }

    static bool hook_called = false;
    static RunPrivilegeLevel captured_level = RunPrivilegeLevel::Low;
    hook_called = false;
    SystemController::set_elevated_privilege_launcher(
        [](const std::wstring& file, const std::wstring&, RunPrivilegeLevel level) -> Status {
            hook_called = true;
            captured_level = level;
            return (file == L"cmd.exe")
                ? Status::success()
                : Status::error(ErrorCode::InvalidArgument, 0, "unexpected");
        });
    auto hook_st = SystemController::run_new_task("cmd.exe", {}, RunPrivilegeLevel::TrustedInstaller);
    KTM_EXPECT_TRUE(hook_called);
    KTM_EXPECT_EQ(captured_level, RunPrivilegeLevel::TrustedInstaller);
    KTM_EXPECT_TRUE(hook_st.ok());

    hook_called = false;
    captured_level = RunPrivilegeLevel::Low;
    SystemController::set_elevated_privilege_launcher(
        [](const std::wstring& file, const std::wstring&, RunPrivilegeLevel level) -> Status {
            hook_called = true;
            captured_level = level;
            const bool quoted_exe = file.size() > 2 && file.front() == L'"' && file.back() == L'"';
            return quoted_exe
                ? Status::success()
                : Status::error(ErrorCode::InvalidArgument, 0, "expected quoted exe path");
        });
    auto relaunch_st = SystemController::relaunch_as_admin();
    SystemController::set_elevated_privilege_launcher(nullptr);

    KTM_EXPECT_TRUE(hook_called);
    KTM_EXPECT_EQ(captured_level, RunPrivilegeLevel::Administrator);
    KTM_EXPECT_TRUE(relaunch_st.ok());
}

int main() {
    ktm::test::run_test("GuardInvalidArguments", test_guard_invalid_arguments);
    ktm::test::run_test("SandboxChildProcessControls", test_sandbox_child_process_controls);
    ktm::test::run_test("RestartSandboxProcess", test_restart_sandbox_process);
    ktm::test::run_test("PrivilegeLauncherHook", test_privilege_launcher_hook);
    return ktm::test::summarize_tests();
}
