-- ============================================================================
-- KTaskManager — xmake build script
--
-- 在 cmd / PowerShell 中（默认平台即 windows）：
--   xmake f -m release                 -- 配置（默认使用 MSVC）
--   xmake                              -- 构建所有已启用目标
--   xmake build KTaskManager           -- 只构建桌面 UI
--   xmake build ktm_unit_tests         -- 构建某个测试
--
-- 在 Git Bash / MSYS2 中需显式指定平台：
--   xmake f -p windows -m release
--   xmake
--
-- 极致最小体积（clang-cl + LTO，需 clang-cl 能正确探测 Windows SDK，
-- 建议在 VS Developer Command Prompt 中执行）：
--   xmake f -p windows --toolchain=clang-cl -m release
--   xmake build KTaskManager
--
-- 开关（对应 CMake 选项）：
--   xmake f -p windows --ktm_build_cli=n --ktm_build_ui=y --ktm_pure_gdi=y --ktm_build_tests=n
-- ============================================================================

set_project("KTaskManager")
local ktm_version = "0.7.3"
set_version(ktm_version)
set_languages("c++20")
set_encodings("utf-8")

-- 本工程仅支持 Windows（MSVC / clang-cl）
set_allowedplats("windows")

add_rules("mode.debug", "mode.release")

-- ==================== 选项（对应 CMake option） ====================
option("ktm_build_cli")
    set_default(true)
    set_description("Build KTaskManager CLI diagnostic tool")
option_end()

option("ktm_build_mcp")
    set_default(true)
    set_description("Build KTaskManager stdio MCP server")
option_end()

option("ktm_build_ui")
    set_default(true)
    set_description("Build KTaskManager KerneTile (KTUI) desktop UI")
option_end()

option("ktm_pure_gdi")
    set_default(true)
    set_description("Build KerneTile UI with pure GDI + CPU rasterizer (zero D3D12)")
option_end()

option("ktm_build_tests")
    set_default(true)
    set_description("Build KTaskManager automated test suite")
option_end()

-- ==================== 全局编译/链接设置 ====================
if is_plat("windows") then
    -- 静态 CRT（Debug 用 MTd，Release 用 MT），零异常、零 RTTI
    set_runtimes(is_mode("debug") and "MTd" or "MT")
    set_exceptions("none")
    add_cxflags("/GR-")
    add_defines(
        "_CRT_SECURE_NO_WARNINGS",
        "NOMINMAX",
        "WIN32_LEAN_AND_MEAN",
        "UNICODE",
        "_UNICODE",
        "_HAS_EXCEPTIONS=0",
        "_HAS_STATIC_RTTI=0"
    )
    add_cxflags("/utf-8")

    if is_mode("release") then
        set_optimize("smallest")
    end

    if get_config("toolchain") == "clang-cl" then
        add_cxflags("/W3", "-Wno-missing-field-initializers", "-Wno-unused-parameter")
        if is_mode("release") then
            -- clang-cl 需用 /clang: 前缀把 GNU 风格标志透传给前端
            add_cxflags("/clang:-ffunction-sections", "/clang:-fdata-sections",
                        "/clang:-fmerge-all-constants", "/clang:-fno-jump-tables", "/clang:-fno-ident")
            add_ldflags("/OPT:REF", "/OPT:ICF", "/DEBUG:NONE")
        end
    else
        add_cxflags("/W4", "/permissive-", "/wd4100", "/wd4201")
        if is_mode("release") then
            add_cxflags("/GF", "/Gy", "/Gw", "/GL")
            add_ldflags("/LTCG", "/OPT:REF", "/OPT:ICF=10", "/DEBUG:NONE", "/INCREMENTAL:NO")
        end
    end
end

-- ==================== ktm_core（纯逻辑内核） ====================
target("ktm_core")
    set_kind("static")
    add_files("core/src/*.cpp")
    add_includedirs("core/include", {public = true})
    add_defines('KTM_APP_VERSION="' .. ktm_version .. '"', {public = true})
    on_load(function (target)
        target:add("includedirs", path.join(target:autogendir(), "generated"))
    end)
    before_build(function (target)
        import("core.project.depend")
        local input = "tools/wsl_agent/ktm_wsl_agent.gz"
        local template = "tools/wsl_agent/agent.hpp.in"
        local output = path.join(target:autogendir(), "generated", "wsl_agent_bin.hpp")
        depend.on_changed(function ()
            local bytes = io.readfile(input, {encoding = "binary"}):gsub(".", function (c)
                return string.format("0x%02x,", c:byte())
            end)
            local digest = hash.sha256(input):sub(1, 8):lower()
            local header = io.readfile(template):gsub("@DIGEST@", digest):gsub("@BYTES@", bytes)
            os.mkdir(path.directory(output))
            io.writefile(output, header)
        end, {files = {input, template, "xmake.lua"}, dependfile = target:dependfile(output),
              changed = target:is_rebuilt() or not os.isfile(output)})
    end)
    add_syslinks(
        "ntdll", "iphlpapi", "wtsapi32", "advapi32", "psapi", "dbghelp",
        "shell32", "version", "ole32", "oleaut32", "powrprof", "setupapi",
        "user32", "gdi32", "dwmapi", "wlanapi", "ws2_32", "uuid", "shlwapi",
        "windowscodecs", "taskschd", "winhttp", "bcrypt", "tdh"
    )
target_end()

-- ==================== ktm_cli（诊断命令行工具） ====================
if has_config("ktm_build_cli") then
    target("ktm_cli")
        set_kind("binary")
        add_files("cli/main.cpp")
        add_deps("ktm_core")
    target_end()
end

-- ==================== KTaskManager（KerneTile / KTUI 桌面 UI） ====================
if has_config("ktm_build_ui") and os.isfile("third_party/kernetile/kernetile.cpp") then
    target("kernetile_sdk")
        set_kind("static")
        add_files("third_party/kernetile/kernetile.cpp")
        add_includedirs("third_party/kernetile", {public = true})
        if has_config("ktm_pure_gdi") then
            add_defines("KERNETILE_PURE_GDI=1", {public = true})
        end
        add_cxflags("/W0", "/bigobj", {force = true})
    target_end()

    target("KTaskManager")
        set_kind("binary")
        add_files("ui/*.cpp")
        add_files("ui/resources/ktaskmgr.rc")
        add_includedirs("ui")
        if has_config("ktm_build_mcp") then
            add_files("mcp/mcp_server.cpp", "mcp/app_modes.cpp")
            add_includedirs("mcp")
            add_defines("KTM_ENABLE_MCP=1")
        end
        add_deps("ktm_core", "kernetile_sdk")
        add_syslinks("gdi32")
        add_cxflags("/bigobj", {force = true})
        -- 使用 main 作为入口，但以 GUI 子系统运行（与 CMake 的 WIN32 + /ENTRY:mainCRTStartup 一致）
        add_ldflags("/SUBSYSTEM:WINDOWS", "/ENTRY:mainCRTStartup", {force = true})
        if is_mode("release") then
            -- Hybrid CRT：去掉动态 UCRT 导入库，改用静态 ucrt.lib
            add_ldflags("/NODEFAULTLIB:libucrt.lib", {force = true})
            add_syslinks("ucrt")
        end
    target_end()
end

-- ==================== 自动化测试 ====================
if has_config("ktm_build_tests") then
    local ktm_tests = {
        { "ktm_unit_tests",                "tests/test_core_unit.cpp" },
        { "ktm_collectors_live_tests",     "tests/test_collectors_live.cpp" },
        { "ktm_controllers_sandbox_tests", "tests/test_controllers_sandbox.cpp" },
        { "ktm_perf_and_icons_tests",      "tests/test_perf_and_icons.cpp" },
    }
    for _, t in ipairs(ktm_tests) do
        target(t[1])
            set_kind("binary")
            add_files(t[2])
            add_includedirs("tests")
            add_deps("ktm_core")
        target_end()
    end
    if has_config("ktm_build_mcp") then
        target("ktm_mcp_unit_tests")
            set_kind("binary")
            add_files("tests/test_mcp_unit.cpp", "mcp/mcp_server.cpp")
            add_includedirs("tests", "mcp")
            add_deps("ktm_core")
        target_end()
    end
end
