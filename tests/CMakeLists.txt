find_package(GTest CONFIG REQUIRED)
find_package(Python3 ${ACECODE_PYTHON_REQUIRED} COMPONENTS Interpreter)

if(Python3_Interpreter_FOUND)
    add_test(
        NAME layer_lint
        COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_SOURCE_DIR}/scripts/layers/check_layers.py
            --repo ${CMAKE_SOURCE_DIR} --layout final --strict
            --output ${CMAKE_CURRENT_BINARY_DIR}/layer-lint.json
    )
    set_tests_properties(layer_lint PROPERTIES LABELS "architecture")
    add_test(
        NAME verify_package_python_unit
        COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_package_unit_test.py
    )
    add_test(
        NAME dev_desktop_script_unit
        COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/dev_desktop_test.py
    )
    set_tests_properties(
        verify_package_python_unit
        dev_desktop_script_unit
        PROPERTIES LABELS "unit"
    )
    add_test(
        NAME macos_portable_package_unit
        COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/macos_portable_package_test.py
    )
    set_tests_properties(macos_portable_package_unit PROPERTIES LABELS "unit")
    add_test(
        NAME windows_setup_builder_unit
        COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/make_setup_test.py
    )
    set_tests_properties(windows_setup_builder_unit PROPERTIES LABELS "unit")
endif()

if(UNIX)
    add_test(
        NAME macos_release_scripts_contract
        COMMAND /bin/bash
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/macos_release_scripts_test.sh
    )
    set_tests_properties(macos_release_scripts_contract PROPERTIES LABELS "unit")

    add_test(
        NAME macos_pkg_installation_contract
        COMMAND /bin/bash
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/macos_pkg_installation_test.sh
    )
    set_tests_properties(macos_pkg_installation_contract PROPERTIES LABELS "unit")

    add_test(
        NAME verify_package_contract
        COMMAND /bin/bash
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_package_test.sh
    )
    set_tests_properties(verify_package_contract PROPERTIES LABELS "unit")
endif()

if(UNIX AND NOT APPLE)
    if(Python3_Interpreter_FOUND)
        add_test(
            NAME linux_chromium_headers
            COMMAND ${Python3_EXECUTABLE} -B
                ${CMAKE_CURRENT_SOURCE_DIR}/scripts/linux_chromium_headers_test.py
        )
        set_tests_properties(linux_chromium_headers PROPERTIES LABELS "unit")
    endif()

    add_test(
        NAME linux_update_zip_contract
        COMMAND /bin/bash
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/linux_update_zip_test.sh
    )
    set_tests_properties(linux_update_zip_contract PROPERTIES LABELS "unit")
endif()

file(GLOB_RECURSE ACECODE_TEST_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp
)

add_executable(acecode_unit_tests ${ACECODE_TEST_SOURCES})

add_executable(acecode_runtime_log_fixture
    ${CMAKE_CURRENT_SOURCE_DIR}/utils/helpers/runtime_log_fixture.cpp
    ${CMAKE_SOURCE_DIR}/src/base/utils/append_file.cpp)
target_link_libraries(acecode_runtime_log_fixture PRIVATE acecode_include_roots ftxui::component)
if(MSVC)
    set_target_properties(acecode_runtime_log_fixture PROPERTIES
        MSVC_RUNTIME_LIBRARY "${ACECODE_MSVC_RUNTIME_LIBRARY}")
elseif(MINGW)
    target_link_options(acecode_runtime_log_fixture PRIVATE -municode)
endif()
add_dependencies(acecode_unit_tests acecode_runtime_log_fixture)
if(Python3_Interpreter_FOUND)
    add_test(NAME runtime_log_append
        COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/runtime_log_append_test.py
            $<TARGET_FILE:acecode_runtime_log_fixture>)
    set_tests_properties(runtime_log_append PROPERTIES LABELS "unit" TIMEOUT 120)
endif()

add_executable(acecode_upgrade_version_fixture
    ${CMAKE_CURRENT_SOURCE_DIR}/upgrade/helpers/version_fixture.cpp)
if(MSVC)
    set_target_properties(acecode_upgrade_version_fixture PROPERTIES
        MSVC_RUNTIME_LIBRARY "${ACECODE_MSVC_RUNTIME_LIBRARY}")
endif()
add_dependencies(acecode_unit_tests acecode_upgrade_version_fixture)
acecode_set_source_define(${CMAKE_CURRENT_SOURCE_DIR}/upgrade/executable_version_test.cpp
    "ACECODE_UPGRADE_VERSION_FIXTURE=\"$<TARGET_FILE:acecode_upgrade_version_fixture>\"")

add_executable(acecode_upgrade_restart_smoke EXCLUDE_FROM_ALL
    ${ACECODE_UPGRADE_RESTART_SMOKE_SOURCES})
target_link_libraries(acecode_upgrade_restart_smoke PRIVATE
    acecode_desktop_support acecode_base_core cpr::cpr nlohmann_json::nlohmann_json)
if(MSVC)
    set_target_properties(acecode_upgrade_restart_smoke PROPERTIES
        MSVC_RUNTIME_LIBRARY "${ACECODE_MSVC_RUNTIME_LIBRARY}")
endif()

target_link_libraries(acecode_unit_tests PRIVATE
    acecode_testable
    GTest::gtest
    GTest::gtest_main
    libzip::zip
    unofficial::sqlite3::sqlite3
)

# Local HTTP fixtures consume the vendored header directly, independently of
# MCP's private include paths in the adapters library.
target_include_directories(acecode_unit_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/tests
    ${CMAKE_SOURCE_DIR}/external/cpp-mcp/common)
target_link_libraries(acecode_unit_tests PRIVATE acecode_include_roots)
if(TARGET acecode_computer_use_native)
    target_link_libraries(acecode_unit_tests PRIVATE acecode_computer_use_native)
    if(ACECODE_COMPUTER_USE_LINUX_AVAILABLE)
        set_source_files_properties(computer_use/native_linux_test.cpp computer_use/linux_keyboard_test.cpp
            PROPERTIES COMPILE_DEFINITIONS ACECODE_HAS_COMPUTER_USE_LINUX=1)
    endif()
    add_dependencies(acecode_unit_tests acecode-computer-use)
    # Runtime tests resolve their sidecar beside the test executable as the
    # production daemon does, including multi-configuration generators.
    add_custom_command(TARGET acecode_unit_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:acecode-computer-use>
            $<TARGET_FILE_DIR:acecode_unit_tests>/$<TARGET_FILE_NAME:acecode-computer-use>
        VERBATIM)
    # Isolated transport tests deliberately substitute a noninteractive worker.
    # Keep its executable directory separate from the real helper and tests.
    set(_computer_broker_dir "${CMAKE_CURRENT_BINARY_DIR}/computer-use-broker/$<CONFIG>")
    add_executable(computer_use_broker_fixture EXCLUDE_FROM_ALL
        ${ACECODE_COMPUTER_USE_BROKER_FIXTURE_SOURCES})
    target_link_libraries(computer_use_broker_fixture PRIVATE nlohmann_json::nlohmann_json)
    set_target_properties(computer_use_broker_fixture PROPERTIES
        OUTPUT_NAME acecode-computer-use RUNTIME_OUTPUT_DIRECTORY "${_computer_broker_dir}")
    add_executable(computer_use_broker_smoke EXCLUDE_FROM_ALL
        ${ACECODE_COMPUTER_USE_BROKER_SMOKE_SOURCES})
    if(ACECODE_COMPUTER_USE_LINUX_AVAILABLE)
        target_compile_definitions(computer_use_broker_smoke PRIVATE ACECODE_HAS_COMPUTER_USE_LINUX=1)
    endif()
    target_link_libraries(computer_use_broker_smoke PRIVATE acecode_include_roots)
    if(WIN32)
        target_link_libraries(computer_use_broker_smoke PRIVATE advapi32)
    endif()
    target_link_libraries(computer_use_broker_smoke PRIVATE nlohmann_json::nlohmann_json)
    set_target_properties(computer_use_broker_smoke PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${_computer_broker_dir}")
    add_dependencies(computer_use_broker_smoke computer_use_broker_fixture)
endif()
if(UNIX AND NOT APPLE AND ACECODE_COMPUTER_USE_LINUX_AVAILABLE)
    if(Python3_Interpreter_FOUND)
        add_test(NAME computer_use_linux_helper_lifecycle
            COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/computer_use/linux_helper_test.py
                $<TARGET_FILE:acecode-computer-use>)
        set_tests_properties(computer_use_linux_helper_lifecycle PROPERTIES
            LABELS "unit" TIMEOUT 30 RUN_SERIAL TRUE)
    endif()
    add_executable(computer_use_native_linux_smoke EXCLUDE_FROM_ALL
        ${CMAKE_CURRENT_SOURCE_DIR}/computer_use/helpers/native_linux_smoke.cpp
        ${ACECODE_COMPUTER_USE_RUNTIME_SOURCE}
        ${ACECODE_COMPUTER_USE_AVAILABILITY_SOURCE}
        ${ACECODE_COMPUTER_USE_PROCESS_SOURCE})
    target_compile_definitions(computer_use_native_linux_smoke PRIVATE ACECODE_HAS_COMPUTER_USE_LINUX=1)
    target_link_libraries(computer_use_native_linux_smoke PRIVATE
        acecode_computer_use_native nlohmann_json::nlohmann_json PkgConfig::ACECODE_X11_COMPUTER_USE)
    target_include_directories(computer_use_native_linux_smoke PRIVATE ${CMAKE_SOURCE_DIR}/src/adapters)
    add_dependencies(computer_use_native_linux_smoke acecode-computer-use)
    add_custom_command(TARGET computer_use_native_linux_smoke POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:acecode-computer-use>
            $<TARGET_FILE_DIR:computer_use_native_linux_smoke>/acecode-computer-use
        VERBATIM)
endif()
if(WIN32)
    # Opt-in: opens (and closes) real Explorer windows on the current desktop.
    add_executable(open_in_explorer_smoke EXCLUDE_FROM_ALL
        ${CMAKE_CURRENT_SOURCE_DIR}/platform/helpers/open_in_explorer_smoke.cpp)
    target_link_libraries(open_in_explorer_smoke PRIVATE acecode_base_core shell32 ole32 oleaut32)
endif()
if(WIN32)
    # Opt-in native fixture: operates only on its own disposable test window.
    add_executable(computer_use_native_smoke EXCLUDE_FROM_ALL
        ${ACECODE_COMPUTER_USE_NATIVE_SMOKE_SOURCES})
    target_link_libraries(computer_use_native_smoke PRIVATE acecode_computer_use_native)
    # P1-01:冒烟源以 test_support/computer_use/ 前缀引用共享的 helper 头,需要 tests 根。
    target_include_directories(computer_use_native_smoke PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    add_dependencies(computer_use_native_smoke acecode-computer-use)
    add_custom_command(TARGET computer_use_native_smoke POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:acecode-computer-use>
            $<TARGET_FILE_DIR:computer_use_native_smoke>/acecode-computer-use.exe
        VERBATIM)
endif()

# Manual, opt-in Windows runtime smoke. It owns an isolated top-level HWND and
# proves that the native Browser host proxies CDP to the exact visible WebView2
# page without an external debug port or ACECode host bindings in web content.
if(WIN32 AND ACECODE_BUILD_DESKTOP)
    add_executable(windows_file_drop_smoke EXCLUDE_FROM_ALL
        ${ACECODE_WINDOWS_FILE_DROP_SMOKE_SOURCES})
    target_link_libraries(windows_file_drop_smoke PRIVATE
        acecode_include_roots acecode_base_core webview::core ole32 shell32 user32)
    if(MSVC)
        set_target_properties(windows_file_drop_smoke PROPERTIES
            MSVC_RUNTIME_LIBRARY "${ACECODE_MSVC_RUNTIME_LIBRARY}")
    endif()

    add_executable(microphone_permission_smoke EXCLUDE_FROM_ALL
        ${ACECODE_MICROPHONE_PERMISSION_SMOKE_SOURCES})
    target_link_libraries(microphone_permission_smoke PRIVATE
        acecode_include_roots acecode_desktop_support acecode_base_core
        webview::core nlohmann_json::nlohmann_json
        ole32 shell32 user32 gdi32 dwmapi)
    if(MSVC)
        set_target_properties(microphone_permission_smoke PROPERTIES
            MSVC_RUNTIME_LIBRARY "${ACECODE_MSVC_RUNTIME_LIBRARY}")
    endif()

    # Opt-in: tests/desktop/renderer_recovery_smoke.py drives it with a tiny
    # V8 heap so the main WebView renderer runs out of memory within seconds.
    add_executable(renderer_recovery_smoke EXCLUDE_FROM_ALL
        ${ACECODE_RENDERER_RECOVERY_SMOKE_SOURCES})
    target_link_libraries(renderer_recovery_smoke PRIVATE
        acecode_include_roots acecode_desktop_support acecode_base_core
        webview::core nlohmann_json::nlohmann_json
        ole32 shell32 user32 gdi32 dwmapi)
    if(MSVC)
        set_target_properties(renderer_recovery_smoke PROPERTIES
            MSVC_RUNTIME_LIBRARY "${ACECODE_MSVC_RUNTIME_LIBRARY}")
    endif()

    # Opt-in: tests/desktop/webview_health_smoke.py drives it through the page
    # probe, the reload of a hung page and the loss of the browser process.
    add_executable(webview_health_smoke EXCLUDE_FROM_ALL
        ${ACECODE_WEBVIEW_HEALTH_SMOKE_SOURCES})
    target_link_libraries(webview_health_smoke PRIVATE
        acecode_include_roots acecode_desktop_support acecode_base_core
        webview::core nlohmann_json::nlohmann_json
        ole32 shell32 user32 gdi32 dwmapi)
    if(MSVC)
        set_target_properties(webview_health_smoke PROPERTIES
            MSVC_RUNTIME_LIBRARY "${ACECODE_MSVC_RUNTIME_LIBRARY}")
    endif()

    # Opt-in: web/scripts/test-slide-show-desktop.mjs runs a slide show in it and
    # checks that the window really covers the screen.
    add_executable(window_fullscreen_smoke EXCLUDE_FROM_ALL
        ${ACECODE_WINDOW_FULLSCREEN_SMOKE_SOURCES})
    target_link_libraries(window_fullscreen_smoke PRIVATE
        acecode_include_roots acecode_desktop_support acecode_base_core
        webview::core nlohmann_json::nlohmann_json
        ole32 shell32 user32 gdi32 dwmapi)
    if(MSVC)
        set_target_properties(window_fullscreen_smoke PROPERTIES
            MSVC_RUNTIME_LIBRARY "${ACECODE_MSVC_RUNTIME_LIBRARY}")
    endif()

    add_executable(agent_browser_host_smoke EXCLUDE_FROM_ALL
        ${ACECODE_AGENT_BROWSER_HOST_SMOKE_SOURCES}
    )
    target_include_directories(agent_browser_host_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(agent_browser_host_smoke PRIVATE acecode_include_roots)
    target_link_libraries(agent_browser_host_smoke PRIVATE
        acecode_desktop_support
        acecode_base_core
        webview::core
        cpr::cpr
        nlohmann_json::nlohmann_json
        ole32 user32 ws2_32 windowscodecs uuid
    )
    if(MSVC)
        set_target_properties(agent_browser_host_smoke PROPERTIES
            MSVC_RUNTIME_LIBRARY "${ACECODE_MSVC_RUNTIME_LIBRARY}"
        )
    endif()

    # Opt-in: cookie storage modes (shared / until_quit / per_session) against a
    # real WebView2 runtime and https://example.com. Prints SMOKE_COOKIE_MODES_OK.
    add_executable(agent_browser_cookie_smoke EXCLUDE_FROM_ALL
        ${ACECODE_AGENT_BROWSER_COOKIE_SMOKE_SOURCES}
    )
    target_link_libraries(agent_browser_cookie_smoke PRIVATE acecode_include_roots)
    target_link_libraries(agent_browser_cookie_smoke PRIVATE
        acecode_desktop_support
        acecode_base_core
        webview::core
        cpr::cpr
        nlohmann_json::nlohmann_json
        ole32 user32 ws2_32
    )
    if(MSVC)
        set_target_properties(agent_browser_cookie_smoke PROPERTIES
            MSVC_RUNTIME_LIBRARY "${ACECODE_MSVC_RUNTIME_LIBRARY}"
        )
    endif()

    # Manual visual/runtime demo for the exact AI pointer overlay used by
    # mouse tools and synthetic events from browser_evaluate. It runs in an
    # isolated native WebView2 host so it never takes over the user's active
    # Browser tab.
    add_executable(agent_browser_pointer_demo EXCLUDE_FROM_ALL
        ${ACECODE_AGENT_BROWSER_POINTER_DEMO_SOURCES}
    )
    target_link_libraries(agent_browser_pointer_demo PRIVATE acecode_include_roots)
    target_link_libraries(agent_browser_pointer_demo PRIVATE
        acecode_desktop_support
        acecode_base_core
        webview::core
        cpr::cpr
        nlohmann_json::nlohmann_json
        ole32 user32 ws2_32
    )
    if(MSVC)
        set_target_properties(agent_browser_pointer_demo PROPERTIES
            MSVC_RUNTIME_LIBRARY "${ACECODE_MSVC_RUNTIME_LIBRARY}"
        )
    endif()
endif()

if(APPLE)
    set_source_files_properties(desktop/titlebar_buttons_mac_test.cpp PROPERTIES
        LANGUAGE OBJCXX COMPILE_OPTIONS "-fobjc-arc")
    add_executable(computer_use_native_mac_smoke MACOSX_BUNDLE EXCLUDE_FROM_ALL
        ${ACECODE_COMPUTER_USE_NATIVE_MAC_SMOKE_SOURCES})
    target_link_libraries(computer_use_native_mac_smoke PRIVATE acecode_include_roots)
    target_link_libraries(computer_use_native_mac_smoke PRIVATE nlohmann_json::nlohmann_json
        "-framework AppKit" "-framework ApplicationServices" "-framework ScreenCaptureKit")
    target_compile_options(computer_use_native_mac_smoke PRIVATE
        "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>" -mmacosx-version-min=14.0)
    set_target_properties(computer_use_native_mac_smoke PROPERTIES
        OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED YES
        MACOSX_BUNDLE_BUNDLE_NAME "ACECode Computer Use Fixture"
        MACOSX_BUNDLE_GUI_IDENTIFIER "dev.acecode.computer-use-fixture")
    add_dependencies(computer_use_native_mac_smoke acecode-computer-use)
    set_property(TARGET computer_use_native_mac_smoke APPEND PROPERTY
        LINK_DEPENDS "$<TARGET_FILE:acecode-computer-use>")
    add_custom_command(TARGET computer_use_native_mac_smoke POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:acecode-computer-use>
            $<TARGET_FILE_DIR:computer_use_native_mac_smoke>/acecode-computer-use
        VERBATIM)
    if(Python3_Interpreter_FOUND)
        add_test(NAME computer_use_macos_helper_lifecycle
            COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/computer_use/macos_helper_test.py
                $<TARGET_FILE:acecode-computer-use>)
        set_tests_properties(computer_use_macos_helper_lifecycle PROPERTIES
            LABELS "unit" TIMEOUT 30 RUN_SERIAL TRUE)
    endif()
    add_executable(agent_browser_host_mac_smoke
        MACOSX_BUNDLE EXCLUDE_FROM_ALL
        ${ACECODE_AGENT_BROWSER_HOST_MAC_SMOKE_SOURCES}
    )
    target_include_directories(agent_browser_host_mac_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(agent_browser_host_mac_smoke PRIVATE
        acecode_desktop_support
        acecode_base_core
        nlohmann_json::nlohmann_json
        "-framework AppKit"
        "-framework ApplicationServices"
        "-framework CoreGraphics"
        "-framework QuartzCore"
        "-framework WebKit"
    )
    target_link_libraries(agent_browser_host_mac_smoke PRIVATE acecode_include_roots)
    set_target_properties(agent_browser_host_mac_smoke PROPERTIES
        MACOSX_BUNDLE_BUNDLE_NAME "ACECode Agent Browser Smoke"
        MACOSX_BUNDLE_GUI_IDENTIFIER "dev.acecode.agent-browser-smoke"
        MACOSX_BUNDLE_INFO_PLIST
            "${CMAKE_SOURCE_DIR}/cmake/macos/ACECodeDesktopInfo.plist.in"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${ACECODE_BUILD_VERSION}"
    )

    # Manual, opt-in check of the Desktop shell's zero-copy iOS Simulator view
    # against a booted simulator:
    #   ios_simulator_view_mac_smoke <udid> <Xcode.app>/Contents/Developer
    add_executable(ios_simulator_view_mac_smoke EXCLUDE_FROM_ALL
        ${ACECODE_IOS_SIMULATOR_VIEW_MAC_SMOKE_SOURCES})
    target_compile_options(ios_simulator_view_mac_smoke PRIVATE -fobjc-arc)
    target_link_libraries(ios_simulator_view_mac_smoke PRIVATE
        acecode_desktop_support acecode_ios_sim_native acecode_include_roots
        "-framework AppKit" "-framework QuartzCore" "-framework IOSurface")

    # Manual, opt-in runtime check. Run the bundle executable directly so its
    # authorization state and click callback remain visible in the terminal.
    add_executable(acecode_macos_notification_smoke
        MACOSX_BUNDLE EXCLUDE_FROM_ALL
        ${ACECODE_MACOS_NOTIFICATION_SMOKE_SOURCES}
    )
    target_link_libraries(acecode_macos_notification_smoke PRIVATE
        acecode_base_core
    )
    target_link_libraries(acecode_macos_notification_smoke PRIVATE acecode_include_roots)
    set_target_properties(acecode_macos_notification_smoke PROPERTIES
        MACOSX_BUNDLE_BUNDLE_NAME "ACECode Notification Smoke"
        MACOSX_BUNDLE_GUI_IDENTIFIER "dev.acecode.notification-smoke"
        MACOSX_BUNDLE_INFO_PLIST
            "${CMAKE_SOURCE_DIR}/cmake/macos/ACECodeDesktopInfo.plist.in"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${ACECODE_BUILD_VERSION}"
    )
endif()

# 测试辅助 binary: 用于 SessionConcurrencyE2E 测试 std::system 起两个子进程
# 验证同 cwd 下多 session 写 canonical 文件。独立 main(),不参与
# gtest_discover_tests。只链接 SessionManager 所在的 domain 库。
add_executable(concurrent_session_writer
    ${CMAKE_CURRENT_SOURCE_DIR}/daemon/helpers/concurrent_session_writer.cpp
)
target_link_libraries(concurrent_session_writer PRIVATE acecode_domain)

add_dependencies(acecode_unit_tests concurrent_session_writer)

# Runtime state is shared by multiple workspace daemons. This helper lets the
# state-file tests race two real processes against the first-start claim.
add_executable(state_file_claim_worker
    ${CMAKE_CURRENT_SOURCE_DIR}/utils/helpers/state_file_claim_worker.cpp
)
target_link_libraries(state_file_claim_worker PRIVATE acecode_base_core)

add_dependencies(acecode_unit_tests state_file_claim_worker)

# Real child used by remote-Web proxy controller tests. It dispatches the same
# hidden command as the production executable without linking the TUI main.
add_executable(remote_web_proxy_test_child
    ${CMAKE_CURRENT_SOURCE_DIR}/web/helpers/remote_web_proxy_child.cpp
)
target_link_libraries(remote_web_proxy_test_child PRIVATE acecode_web)

add_dependencies(acecode_unit_tests remote_web_proxy_test_child)

# 测试辅助 MCP stdio server: 用于 McpManager 异步启动测试走真实
# stdio JSON-RPC 路径,避免依赖外部 node/python。
add_executable(mcp_stdio_test_server
    ${CMAKE_CURRENT_SOURCE_DIR}/tool/helpers/mcp_stdio_test_server.cpp
)
target_link_libraries(mcp_stdio_test_server PRIVATE
    nlohmann_json::nlohmann_json
)
add_dependencies(acecode_unit_tests mcp_stdio_test_server)

# 测试辅助 LSP stdio server: LspClient 集成测试走真实进程/管道/
# Content-Length 分帧路径,不依赖外部 node / 真实 clangd。
add_executable(fake_lsp_server
    ${CMAKE_CURRENT_SOURCE_DIR}/lsp/helpers/fake_lsp_server.cpp
)
target_link_libraries(fake_lsp_server PRIVATE
    nlohmann_json::nlohmann_json
)
add_dependencies(acecode_unit_tests fake_lsp_server)

# 测试辅助的外部平台插件:消息通道插件传输层走真实进程与 stdio 管道
# (openspec add-channel-platform-plugins)。
add_executable(fake_channel_plugin
    ${CMAKE_CURRENT_SOURCE_DIR}/channels/helpers/fake_channel_plugin.cpp
)
target_link_libraries(fake_channel_plugin PRIVATE
    nlohmann_json::nlohmann_json
)
add_dependencies(acecode_unit_tests fake_channel_plugin)

# JSONL stdout process probe: links the production writer directly so tests can
# verify flush/backpressure/broken-pipe behavior through a real OS pipe without
# starting a provider-backed headless session.
add_executable(headless_jsonl_process_driver
    ${CMAKE_CURRENT_SOURCE_DIR}/headless/headless_jsonl_process_driver.cpp
    ${CMAKE_SOURCE_DIR}/src/apps/headless/headless_jsonl.cpp
)
target_link_libraries(headless_jsonl_process_driver PRIVATE acecode_include_roots)
target_link_libraries(headless_jsonl_process_driver PRIVATE
    nlohmann_json::nlohmann_json
)
add_dependencies(acecode_unit_tests headless_jsonl_process_driver)

# 空转子进程:只负责活着,给「子进程有没有带走父进程无关句柄」这类启动点测试用。
# 不链接任何项目库;参数一律忽略,能顶替命令行由被测代码写死的可执行文件。
add_executable(idle_test_child
    ${CMAKE_CURRENT_SOURCE_DIR}/platform/helpers/idle_child.cpp
)
add_dependencies(acecode_unit_tests idle_test_child)

# 注入 helper 绝对路径给测试代码(避免 ctest cwd 不确定问题)
target_compile_definitions(acecode_unit_tests PRIVATE
    ACECODE_CONCURRENT_SESSION_WRITER_PATH="$<TARGET_FILE:concurrent_session_writer>"
    ACECODE_STATE_FILE_CLAIM_WORKER_PATH="$<TARGET_FILE:state_file_claim_worker>"
    ACECODE_REMOTE_WEB_PROXY_CHILD_PATH="$<TARGET_FILE:remote_web_proxy_test_child>"
    ACECODE_MCP_STDIO_TEST_SERVER_PATH="$<TARGET_FILE:mcp_stdio_test_server>"
    ACECODE_FAKE_LSP_SERVER_PATH="$<TARGET_FILE:fake_lsp_server>"
    ACECODE_FAKE_CHANNEL_PLUGIN_PATH="$<TARGET_FILE:fake_channel_plugin>"
    ACECODE_HEADLESS_JSONL_DRIVER_PATH="$<TARGET_FILE:headless_jsonl_process_driver>"
    ACECODE_IDLE_TEST_CHILD_PATH="$<TARGET_FILE:idle_test_child>"
)

# winpty spike/冒烟测试需要 winpty-agent.exe 在单测 exe 同目录
# (findAgentProgram 未设置覆盖路径时的 fallback 查找位置)。
if(WIN32)
    # The spike test calls WinPTY directly; base_host keeps it private.
    target_link_libraries(acecode_unit_tests PRIVATE winpty_static)
    add_custom_command(TARGET acecode_unit_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:winpty-agent>
            $<TARGET_FILE_DIR:acecode_unit_tests>
    )
    add_dependencies(acecode_unit_tests winpty-agent)
endif()

include(GoogleTest)
# DISCOVERY_MODE PRE_TEST:ctest 运行时才执行 --gtest_list_tests。默认 5 秒的发现超时在
# macOS runner 上不够(60MB 二进制首次启动列举 5000+ 用例就超时,整份 ctest 直接失败);
# P0-07 的四平台基线采集靠 ctest 逐用例隔离运行,这里放宽到 300 秒。
gtest_discover_tests(acecode_unit_tests
    PROPERTIES LABELS "unit"
    DISCOVERY_MODE PRE_TEST
    DISCOVERY_TIMEOUT 300
)

# 预编译依赖包:测试程序和它拉起的各个辅助进程旁边都要有依赖的 DLL。
acecode_devkit_deploy_runtime()

if(ACECODE_ENABLE_MOBILE_REMOTE)
    # 整个目录都要带上开关:文件里的用例全包在 #ifdef 里,漏一个就悄悄不编。
    file(GLOB ACECODE_MOBILE_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/daemon/mobile/*_test.cpp)
    set_source_files_properties(${ACECODE_MOBILE_TEST_SOURCES}
        PROPERTIES COMPILE_DEFINITIONS "ACECODE_ENABLE_MOBILE_REMOTE=1;ACECODE_TEST_FIXTURES=\"${CMAKE_CURRENT_SOURCE_DIR}/fixtures\"")
    target_link_libraries(acecode_unit_tests PRIVATE ace_mobile_host ace_mobile_core)
endif()
