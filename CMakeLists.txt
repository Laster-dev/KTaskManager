cmake_minimum_required(VERSION 3.20)
# Keep the version literal in one place. Xmake's project scope cannot read files.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/xmake.lua")
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/xmake.lua" KTM_VERSION_LINE REGEX "^local ktm_version = ")
string(REGEX MATCH "[0-9]+[.][0-9]+[.][0-9]+" KTM_VERSION "${KTM_VERSION_LINE}")
project(KTaskManager VERSION "${KTM_VERSION}" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ==================== Emscripten / WebAssembly Live Demo Target ====================
if (EMSCRIPTEN)
    add_library(kernetile_sdk STATIC
        third_party/kernetile/kernetile.cpp
    )
    target_include_directories(kernetile_sdk PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/kernetile
    )
    target_compile_options(kernetile_sdk PRIVATE
        -Wno-everything
        $<$<CONFIG:Release>:-Oz>
        $<$<CONFIG:Release>:-flto>
        $<$<CONFIG:Release>:-ffunction-sections>
        $<$<CONFIG:Release>:-fdata-sections>
        $<$<CONFIG:Release>:-mbulk-memory>
        $<$<CONFIG:Release>:-mnontrapping-fptoint>
        $<$<CONFIG:Release>:-msign-ext>
        $<$<CONFIG:Release>:-mmutable-globals>
    )

    add_executable(KTaskManagerWasm
        wasm/mock_core.cpp
        core/src/proxy_topology.cpp
        core/src/query.cpp
        core/src/i18n.cpp
        ui/ui_state.cpp
        ui/page_processes.cpp
        ui/page_performance.cpp
        ui/page_process_monitor.cpp
        ui/page_details.cpp
        ui/page_tabs.cpp
        ui/page_connections.cpp
        ui/page_wsl.cpp
        ui/main.cpp
    )
    target_include_directories(KTaskManagerWasm PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/core/include
        ${CMAKE_CURRENT_SOURCE_DIR}/ui
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/kernetile
    )
    target_compile_definitions(KTaskManagerWasm PRIVATE
        KTM_APP_VERSION="${PROJECT_VERSION}"
    )
    target_link_libraries(KTaskManagerWasm PRIVATE kernetile_sdk)
    set_target_properties(KTaskManagerWasm PROPERTIES
        OUTPUT_NAME "ktaskmgr_wasm"
        SUFFIX ".js"
    )
    target_compile_options(KTaskManagerWasm PRIVATE
        $<$<CONFIG:Release>:-Oz>
        $<$<CONFIG:Release>:-flto>
        $<$<CONFIG:Release>:-ffunction-sections>
        $<$<CONFIG:Release>:-fdata-sections>
        $<$<CONFIG:Release>:-mbulk-memory>
        $<$<CONFIG:Release>:-mnontrapping-fptoint>
        $<$<CONFIG:Release>:-msign-ext>
        $<$<CONFIG:Release>:-mmutable-globals>
    )
    target_link_options(KTaskManagerWasm PRIVATE
        "-sALLOW_MEMORY_GROWTH=1"
        "-sNO_EXIT_RUNTIME=1"
        "-sMODULARIZE=1"
        "-sEXPORT_NAME=createKtuiApp"
        "-sENVIRONMENT=web"
        "-sEXPORTED_RUNTIME_METHODS=['stringToUTF8','UTF8ToString','lengthBytesUTF8']"
        $<$<CONFIG:Release>:-Oz>
        $<$<CONFIG:Release>:-flto>
        $<$<CONFIG:Release>:-mbulk-memory>
        $<$<CONFIG:Release>:-mnontrapping-fptoint>
        $<$<CONFIG:Release>:-msign-ext>
        $<$<CONFIG:Release>:-mmutable-globals>
        $<$<CONFIG:Release>:-Wl,--gc-sections>
        $<$<CONFIG:Release>:-Wl,--strip-debug>
        $<$<CONFIG:Release>:-sASSERTIONS=0>
        $<$<CONFIG:Release>:-sDISABLE_EXCEPTION_CATCHING=1>
        $<$<CONFIG:Release>:-sSUPPORT_LONGJMP=0>
        $<$<CONFIG:Release>:-sMALLOC=emmalloc>
        $<$<CONFIG:Release>:-sFILESYSTEM=0>
        $<$<CONFIG:Release>:-sWASM_BIGINT=1>
        $<$<CONFIG:Release>:-sMIN_CHROME_VERSION=91>
        $<$<CONFIG:Release>:-sMIN_FIREFOX_VERSION=89>
        $<$<CONFIG:Release>:-sMIN_SAFARI_VERSION=150000>
    )
    return()
endif()

option(BUILD_TESTING "Build KTaskManager automated test suite" ON)
option(KTM_BUILD_CLI "Build KTaskManager CLI diagnostic tool" ON)
option(KTM_ENABLE_MCP "Enable embedded stdio MCP and CLI modes in KTaskManager.exe" ON)
option(KTM_BUILD_UI "Build KTaskManager KerneTile (KTUI) desktop UI" ON)
option(KTM_PURE_GDI "Build KerneTile UI with pure GDI + CPU rasterizer (zero D3D12)" OFF)

if (MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    string(REPLACE "/GR" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    add_compile_definitions(
        _CRT_SECURE_NO_WARNINGS
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        UNICODE
        _UNICODE
        _HAS_EXCEPTIONS=0
        _HAS_STATIC_RTTI=0
    )
    if (CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        string(REPLACE "/O2" "" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
        string(REPLACE "/Ob2" "" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
        add_compile_options(
            /W3
            /utf-8
            /EHs-c-
            /GR-
            -Wno-missing-field-initializers
            -Wno-unused-parameter
            $<$<CONFIG:Release>:/GS->
            $<$<CONFIG:Release>:/clang:-Oz>
            $<$<CONFIG:Release>:/clang:-ffunction-sections>
            $<$<CONFIG:Release>:/clang:-fdata-sections>
            $<$<CONFIG:Release>:/clang:-fmerge-all-constants>
            $<$<CONFIG:Release>:/clang:-fno-jump-tables>
            $<$<CONFIG:Release>:/clang:-fno-ident>
            $<$<CONFIG:Release>:/clang:-flto>
        )
        add_link_options(
            $<$<CONFIG:Release>:/OPT:REF>
            $<$<CONFIG:Release>:/OPT:ICF>
            $<$<CONFIG:Release>:/OPT:LLDLTO=3>
            $<$<CONFIG:Release>:/mllvm:-enable-merge-functions>
            $<$<CONFIG:Release>:/DEBUG:NONE>
        )
    else()
        string(REPLACE "/O2" "/O1" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
        string(REPLACE "/Ob2" "/Ob1" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
        add_compile_options(
            /W4
            /permissive-
            /utf-8
            /EHs-c-
            /GR-
            /wd4100
            /wd4201
            $<$<CONFIG:Release>:/O1>
            $<$<CONFIG:Release>:/Os>
            $<$<CONFIG:Release>:/GF>
            $<$<CONFIG:Release>:/Gy>
            $<$<CONFIG:Release>:/Gw>
            $<$<CONFIG:Release>:/GL>
        )
        add_link_options(
            $<$<CONFIG:Release>:/LTCG>
            $<$<CONFIG:Release>:/OPT:REF>
            $<$<CONFIG:Release>:/OPT:ICF=10>
            $<$<CONFIG:Release>:/DEBUG:NONE>
            $<$<CONFIG:Release>:/INCREMENTAL:NO>
        )
    endif()
endif()

# ==================== ktm_core (Pure Logic Kernel) ====================
file(GLOB KTM_CORE_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/core/include/ktm/*.hpp"
)

set(KTM_CORE_SOURCES
    core/src/win_utils.cpp
    core/src/platform_win32.cpp
    core/src/icon_cache.cpp
    core/src/signature_cache.cpp
    core/src/network_monitor.cpp
    core/src/process_etw_monitor.cpp
    core/src/process_collector.cpp
    core/src/performance_collector.cpp
    core/src/app_history_collector.cpp
    core/src/startup_collector.cpp
    core/src/user_collector.cpp
    core/src/service_collector.cpp
    core/src/connection_collector.cpp
    core/src/proxy_topology.cpp
    core/src/controllers.cpp
    core/src/elevated_privilege_launcher.cpp
    core/src/query.cpp
    core/src/engine.cpp
    core/src/config.cpp
    core/src/i18n.cpp
    core/src/updater.cpp
    core/src/wsl_manager.cpp
)

add_library(ktm_core STATIC ${KTM_CORE_SOURCES})

set_source_files_properties(
    ${KTM_CORE_SOURCES}
    PROPERTIES OBJECT_DEPENDS "${KTM_CORE_HEADERS}"
)
file(GLOB KTM_I18N_TABLES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/core/src/i18n/*.inc"
)
set_source_files_properties(
    core/src/i18n.cpp
    PROPERTIES OBJECT_DEPENDS "${KTM_CORE_HEADERS};${KTM_I18N_TABLES}"
)

# Track both the generated header and its inputs, even with localized MSVC dependency output.
set(KTM_WSL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tools/wsl_agent")
set(KTM_WSL_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/wsl_agent_bin.hpp")
add_custom_command(
    OUTPUT "${KTM_WSL_HEADER}"
    COMMAND "${CMAKE_COMMAND}" "-DOUTPUT=${KTM_WSL_HEADER}" -P "${KTM_WSL_DIR}/embed.cmake"
    DEPENDS "${KTM_WSL_DIR}/ktm_wsl_agent.gz" "${KTM_WSL_DIR}/agent.hpp.in" "${KTM_WSL_DIR}/embed.cmake"
    VERBATIM
)
target_sources(ktm_core PRIVATE "${KTM_WSL_HEADER}")
set_property(SOURCE core/src/wsl_manager.cpp APPEND PROPERTY OBJECT_DEPENDS "${KTM_WSL_HEADER}")

target_include_directories(ktm_core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core/include
    PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated
)

target_compile_definitions(ktm_core PUBLIC
    KTM_APP_VERSION="${PROJECT_VERSION}"
)

target_link_libraries(ktm_core PUBLIC
    ntdll
    iphlpapi
    wtsapi32
    advapi32
    psapi
    dbghelp
    shell32
    version
    ole32
    oleaut32
    powrprof
    setupapi
    user32
    gdi32
    dwmapi
    ws2_32
    uuid
    shlwapi
    windowscodecs
    taskschd
    winhttp
    bcrypt
    tdh
)

# Localized MSVC /showIncludes output is not recognized by all Ninja versions.
# Keep the CLI/MCP translation units in sync with public snapshot and JSON layouts.
file(GLOB KTM_MCP_HEADERS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mcp/*.hpp")
set_source_files_properties(mcp/mcp_server.cpp mcp/app_modes.cpp tests/test_mcp_unit.cpp
    PROPERTIES OBJECT_DEPENDS "${KTM_CORE_HEADERS};${KTM_MCP_HEADERS}")
set_source_files_properties(cli/main.cpp PROPERTIES OBJECT_DEPENDS "${KTM_CORE_HEADERS}")

# ==================== ktm_cli (Diagnostic CLI Tool) ====================
if (KTM_BUILD_CLI)
    add_executable(ktm_cli cli/main.cpp)
    target_link_libraries(ktm_cli PRIVATE ktm_core)
endif()

# ==================== KTaskManager (KerneTile / KTUI Desktop UI) ====================
if (KTM_BUILD_UI AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/kernetile/kernetile.cpp")
    add_library(kernetile_sdk STATIC
        third_party/kernetile/kernetile.cpp
    )
    target_include_directories(kernetile_sdk PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/kernetile
    )
    if (KTM_PURE_GDI)
        target_compile_definitions(kernetile_sdk PUBLIC KERNETILE_PURE_GDI=1)
    endif()
    if (MSVC)
        target_compile_options(kernetile_sdk PRIVATE /W0 /bigobj)
        if (NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            set_target_properties(kernetile_sdk PROPERTIES STATIC_LIBRARY_OPTIONS "$<$<CONFIG:Release>:/LTCG>")
            set_target_properties(ktm_core PROPERTIES STATIC_LIBRARY_OPTIONS "$<$<CONFIG:Release>:/LTCG>")
        endif()
    endif()

    add_library(ktm_ui OBJECT
        ui/ui_state.cpp
        ui/page_processes.cpp
        ui/page_performance.cpp
        ui/page_process_monitor.cpp
        ui/page_details.cpp
        ui/page_tabs.cpp
        ui/page_connections.cpp
        ui/page_wsl.cpp
        ui/win32_tray.cpp
    )
    target_include_directories(ktm_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/ui)
    target_link_libraries(ktm_ui PUBLIC ktm_core kernetile_sdk gdi32)
    add_executable(KTaskManager WIN32
        ui/main.cpp
        ui/resources/ktaskmgr.rc
        $<$<BOOL:${KTM_ENABLE_MCP}>:mcp/mcp_server.cpp>
        $<$<BOOL:${KTM_ENABLE_MCP}>:mcp/app_modes.cpp>
    )
    target_compile_definitions(KTaskManager PRIVATE $<$<BOOL:${KTM_ENABLE_MCP}>:KTM_ENABLE_MCP=1>)
    target_include_directories(KTaskManager PRIVATE
        $<$<BOOL:${KTM_ENABLE_MCP}>:${CMAKE_CURRENT_SOURCE_DIR}/mcp>
    )
    target_link_libraries(KTaskManager PRIVATE ktm_ui)
    file(GLOB KTM_UI_HEADERS CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/ui/*.hpp"
    )
    set_source_files_properties(
        third_party/kernetile/kernetile.cpp
        PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/kernetile/kernetile.hpp"
    )
    set_source_files_properties(
        ui/ui_state.cpp
        ui/page_processes.cpp
        ui/page_performance.cpp
        ui/page_process_monitor.cpp
        ui/page_details.cpp
        ui/page_tabs.cpp
        ui/page_connections.cpp
        ui/page_wsl.cpp
        ui/win32_tray.cpp
        ui/main.cpp
        PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/kernetile/kernetile.hpp;${KTM_CORE_HEADERS};${KTM_UI_HEADERS}"
    )
    if (MSVC)
        target_compile_options(ktm_ui PRIVATE /bigobj)
        target_compile_options(KTaskManager PRIVATE /bigobj)
        target_link_libraries(KTaskManager PRIVATE delayimp)
        target_link_options(KTaskManager PRIVATE
            "/SUBSYSTEM:WINDOWS"
            "/ENTRY:mainCRTStartup"
            "/DELAYLOAD:dbghelp.dll"
            "/DELAYLOAD:setupapi.dll"
            "/DELAYLOAD:winhttp.dll"
            "/DELAYLOAD:wtsapi32.dll"
            "/DELAYLOAD:powrprof.dll"
            "/DELAYLOAD:iphlpapi.dll"
            "/DELAYLOAD:ws2_32.dll"
            "/DELAYLOAD:version.dll"
            "/DELAYLOAD:dwmapi.dll"
            "/DELAYLOAD:bcrypt.dll"
            "/DELAYLOAD:shlwapi.dll"
            "/DELAYLOAD:tdh.dll"
            $<$<CONFIG:Release>:/NODEFAULTLIB:libucrt.lib>
            $<$<CONFIG:Release>:ucrt.lib>
        )
    endif()
endif()

# ==================== Automated Test Suite ====================
if (BUILD_TESTING)
    enable_testing()

    function(add_ktm_test test_name source_file)
        add_executable(${test_name} ${source_file})
        target_include_directories(${test_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        target_link_libraries(${test_name} PRIVATE ktm_core)
        set_source_files_properties(${source_file} PROPERTIES OBJECT_DEPENDS "${KTM_CORE_HEADERS}")
        add_test(NAME ${test_name} COMMAND ${test_name})
    endfunction()

    add_ktm_test(ktm_unit_tests                tests/test_core_unit.cpp)
    add_ktm_test(ktm_collectors_live_tests     tests/test_collectors_live.cpp)
    set_tests_properties(ktm_collectors_live_tests PROPERTIES TIMEOUT 60)
    add_ktm_test(ktm_controllers_sandbox_tests tests/test_controllers_sandbox.cpp)
    add_ktm_test(ktm_perf_and_icons_tests      tests/test_perf_and_icons.cpp)

    if (TARGET ktm_ui)
        add_ktm_test(ktm_ui_state_tests tests/test_ui_state.cpp)
        target_link_libraries(ktm_ui_state_tests PRIVATE ktm_ui)
        set_property(SOURCE tests/test_ui_state.cpp APPEND PROPERTY OBJECT_DEPENDS
            "${KTM_UI_HEADERS};${CMAKE_CURRENT_SOURCE_DIR}/third_party/kernetile/kernetile.hpp")
        if (MSVC)
            target_compile_options(ktm_ui_state_tests PRIVATE /bigobj)
        endif()
    endif()

    if (KTM_ENABLE_MCP)
        add_executable(ktm_mcp_unit_tests
            tests/test_mcp_unit.cpp
            mcp/mcp_server.cpp
        )
        target_include_directories(ktm_mcp_unit_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests
            ${CMAKE_CURRENT_SOURCE_DIR}/mcp
        )
        target_link_libraries(ktm_mcp_unit_tests PRIVATE ktm_core)
        add_test(NAME ktm_mcp_unit_tests COMMAND ktm_mcp_unit_tests)
        find_program(KTM_PWSH NAMES pwsh)
        if (TARGET KTaskManager AND TARGET ktm_cli AND KTM_PWSH)
            add_test(NAME ktm_cli_tests COMMAND "${KTM_PWSH}" -NoProfile -NonInteractive
                -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cli.ps1"
                -Desktop "$<TARGET_FILE:KTaskManager>" -Standalone "$<TARGET_FILE:ktm_cli>")
            set_tests_properties(ktm_cli_tests PROPERTIES TIMEOUT 120)
        endif()
    endif()
endif()
