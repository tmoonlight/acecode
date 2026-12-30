# 被多个 target 或子目录引用的源码只登记一次，搬迁时不会遗漏独立冒烟目标。
set(ACECODE_MAIN_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/cli/main.cpp")
set(ACECODE_UPGRADE_MANIFEST_SOURCE "${CMAKE_SOURCE_DIR}/src/adapters/upgrade/manifest.cpp")
set(ACECODE_CHANNEL_BRIDGE_SOURCE "${CMAKE_SOURCE_DIR}/src/host/channels/bridge.cpp")
set(ACECODE_WINPTY_AGENT_LOCATION_SOURCE "${CMAKE_SOURCE_DIR}/src/base/pty/winpty_agent_location.cpp")
set(ACECODE_DEEPIN_WINDOW_EFFECTS_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/deepin_window_effects.cpp")
set(ACECODE_DESKTOP_MAIN_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/main.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_cookie_bridge.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/page_annotation_bridge.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/open_in_explorer_bridge.cpp")
if(ACECODE_ENABLE_MOBILE_REMOTE)
    list(APPEND ACECODE_DESKTOP_MAIN_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/mobile_pairing_bridge.cpp")
endif()
set(ACECODE_MACOS_CLI_LAUNCHER_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/macos_cli_launcher.cpp")
set(ACECODE_DESKTOP_SPLASH_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/splash_screen.cpp")
# 面板窗口的 Windows 实现依赖 WebView2,与 web_host.cpp 同进同出(各冒烟目标一并带上)。
set(ACECODE_DESKTOP_WEB_HOST_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/web_host.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/panel_window_win.cpp")
set(ACECODE_DESKTOP_PANEL_WINDOW_MAC_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/panel_window_mac.mm")
set(ACECODE_DESKTOP_PET_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/desktop_pet.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/desktop_pet_crystal_win.cpp")
set(ACECODE_DESKTOP_PET_MAC_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/desktop_pet_mac.mm")
set(ACECODE_DESKTOP_LINUX_CHROMIUM_SOURCE
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/linux_chromium_webview.cpp")
set(ACECODE_DESKTOP_LINUX_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/linux_desktop.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/linux_webkit_lazy.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/panel_window_linux.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/splash_window_linux.cpp"
    ${ACECODE_DESKTOP_LINUX_CHROMIUM_SOURCE})
set(ACECODE_AGENT_BROWSER_HOST_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_host.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_native_commands_win.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_windows_helpers.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_page_scripts.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_host_common.cpp")
set(ACECODE_AGENT_BROWSER_HOST_LINUX_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_host_linux.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_host_linux_page.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_host_linux_store.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_host_linux_proxy.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_page_scripts.cpp"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_host_common.cpp")
set(ACECODE_AGENT_BROWSER_HOST_MAC_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_host_mac.mm"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_capture_mac.mm"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_macos_helpers.mm"
    "${CMAKE_SOURCE_DIR}/src/apps/desktop/agent_browser_host_common.cpp")
set(ACECODE_IOS_SIMULATOR_VIEW_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/ios_simulator_view.cpp")
set(ACECODE_IOS_SIMULATOR_VIEW_MAC_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/ios_simulator_view_mac.mm")
set(ACECODE_IOS_SIMULATOR_VIEW_BRIDGE_SOURCE "${CMAKE_SOURCE_DIR}/src/apps/desktop/ios_simulator_view_bridge.cpp")
set(ACECODE_BROWSER_CDP_SOURCE "${CMAKE_SOURCE_DIR}/src/adapters/tool/agent_browser/cdp_client.cpp")
set(ACECODE_BROWSER_POINTER_SOURCE "${CMAKE_SOURCE_DIR}/src/adapters/tool/agent_browser/browser_pointer_overlay.cpp")
set(ACECODE_PROCESS_RESOURCES_SOURCE "${CMAKE_SOURCE_DIR}/src/base/platform/process/unique_resources.cpp")
set(ACECODE_COMPUTER_USE_RUNTIME_SOURCE "${CMAKE_SOURCE_DIR}/src/adapters/computer_use/runtime.cpp")
set(ACECODE_COMPUTER_USE_AVAILABILITY_SOURCE "${CMAKE_SOURCE_DIR}/src/adapters/computer_use/availability.cpp")
set(ACECODE_COMPUTER_USE_PROCESS_SOURCE "${CMAKE_SOURCE_DIR}/src/adapters/computer_use/helper_process_posix.cpp")
set(ACECODE_COMPUTER_USE_MAIN_SOURCE "${CMAKE_SOURCE_DIR}/src/adapters/computer_use/helper_main.cpp")
set(ACECODE_COMPUTER_USE_MAC_MAIN_SOURCE "${CMAKE_SOURCE_DIR}/src/adapters/computer_use/helper_main_macos.mm")
set(ACECODE_COMPUTER_USE_LINUX_MAIN_SOURCE "${CMAKE_SOURCE_DIR}/src/adapters/computer_use/helper_main_linux.cpp")
set(ACECODE_COMPUTER_USE_WINDOWS_SOURCES
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/native_windows.cpp
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/pointer_capture.cpp
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/pointer_overlay.cpp)
set(ACECODE_COMPUTER_USE_MAC_SOURCES
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/native_macos.mm
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/macos_windows.mm
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/macos_accessibility.mm
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/macos_capture.mm
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/macos_input.mm
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/macos_pointer.mm)
set(ACECODE_COMPUTER_USE_LINUX_SOURCES
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/native_linux.cpp
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/linux_x11.cpp
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/linux_apps.cpp
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/linux_capture.cpp
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/linux_input.cpp
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/linux_ime.cpp
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/linux_pointer.cpp
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/linux_accessibility.cpp
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/linux_kwin.cpp
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/linux_kwin_bridge.cpp
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/kwin_fake_input_protocol.c
    ${CMAKE_SOURCE_DIR}/src/adapters/computer_use/kwin_plasma_window_protocol.c)
set(ACECODE_COMPUTER_USE_LINUX_ALL_SOURCES
    ${ACECODE_COMPUTER_USE_LINUX_SOURCES}
    ${ACECODE_COMPUTER_USE_LINUX_MAIN_SOURCE})
# iOS Simulator (macOS only): Objective-C++ over Xcode's private
# CoreSimulator / SimulatorKit, loaded at runtime. The native library is the
# simulator access shared by the acecode-ios-sim helper and the Desktop
# shell's zero-copy view; the rest is helper-only.
set(ACECODE_IOS_SIM_NATIVE_SOURCES
    ${CMAKE_SOURCE_DIR}/src/adapters/tool/ios_simulator/helper/sim_core.mm
    ${CMAKE_SOURCE_DIR}/src/adapters/tool/ios_simulator/helper/sim_guest.mm
    ${CMAKE_SOURCE_DIR}/src/adapters/tool/ios_simulator/helper/sim_framebuffer.mm)
set(ACECODE_IOS_SIM_HELPER_SOURCES
    ${CMAKE_SOURCE_DIR}/src/adapters/tool/ios_simulator/helper/helper_main.mm
    ${CMAKE_SOURCE_DIR}/src/adapters/tool/ios_simulator/helper/sim_output.mm
    ${CMAKE_SOURCE_DIR}/src/adapters/tool/ios_simulator/helper/sim_hid.mm
    ${CMAKE_SOURCE_DIR}/src/adapters/tool/ios_simulator/helper/sim_display.mm
    ${CMAKE_SOURCE_DIR}/src/adapters/tool/ios_simulator/helper/sim_ax.mm)
set(ACECODE_NATIVE_BRIDGE_MAC_SOURCES
    ${CMAKE_SOURCE_DIR}/src/base/platform/native_ui/folder_picker_mac.mm
    ${CMAKE_SOURCE_DIR}/src/base/platform/native_ui/notifications_mac.mm)
set(ACECODE_DESKTOP_OBJCXX_SOURCES
    ${CMAKE_SOURCE_DIR}/src/apps/desktop/tray_icon_win.cpp
    ${CMAKE_SOURCE_DIR}/src/apps/desktop/titlebar_buttons_mac.cpp
    ${CMAKE_SOURCE_DIR}/src/apps/desktop/window_placement_mac.cpp
    ${ACECODE_DESKTOP_WEB_HOST_SOURCE})
set(ACECODE_UPGRADE_MAC_SOURCE "${CMAKE_SOURCE_DIR}/src/adapters/upgrade/macos_app_installer.mm")

set(ACECODE_UPGRADE_RESTART_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/upgrade_restart_smoke.cpp)
set(ACECODE_COMPUTER_USE_BROKER_FIXTURE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/computer_use/helpers/broker_fixture.cpp)
set(ACECODE_COMPUTER_USE_BROKER_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/computer_use/helpers/broker_smoke.cpp
    ${ACECODE_COMPUTER_USE_RUNTIME_SOURCE}
    ${ACECODE_PROCESS_RESOURCES_SOURCE})
if(UNIX)
    list(APPEND ACECODE_COMPUTER_USE_BROKER_SMOKE_SOURCES
        ${ACECODE_COMPUTER_USE_PROCESS_SOURCE})
endif()
set(ACECODE_COMPUTER_USE_NATIVE_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/computer_use/helpers/native_smoke.cpp
    ${CMAKE_SOURCE_DIR}/tests/computer_use/helpers/ole_drag_fixture.cpp
    ${ACECODE_COMPUTER_USE_RUNTIME_SOURCE}
    ${ACECODE_PROCESS_RESOURCES_SOURCE})
set(ACECODE_COMPUTER_USE_NATIVE_MAC_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/computer_use/helpers/native_macos_smoke.mm
    ${ACECODE_COMPUTER_USE_RUNTIME_SOURCE}
    ${ACECODE_COMPUTER_USE_AVAILABILITY_SOURCE}
    ${ACECODE_COMPUTER_USE_PROCESS_SOURCE})
set(ACECODE_AGENT_BROWSER_HOST_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/agent_browser_host_smoke.cpp
    ${ACECODE_AGENT_BROWSER_HOST_SOURCE}
    ${ACECODE_BROWSER_CDP_SOURCE})
set(ACECODE_AGENT_BROWSER_COOKIE_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/agent_browser_cookie_smoke.cpp
    ${ACECODE_AGENT_BROWSER_HOST_SOURCE}
    ${ACECODE_BROWSER_CDP_SOURCE})
set(ACECODE_MICROPHONE_PERMISSION_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/microphone_permission_smoke.cpp
    ${ACECODE_DESKTOP_WEB_HOST_SOURCE})
set(ACECODE_MINI_PET_INPUT_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/mini_pet_input_smoke.cpp
    ${ACECODE_DESKTOP_WEB_HOST_SOURCE}
    ${CMAKE_SOURCE_DIR}/src/apps/desktop/desktop_pet.cpp
    ${CMAKE_SOURCE_DIR}/src/apps/desktop/desktop_pet_crystal_win.cpp)
set(ACECODE_RENDERER_RECOVERY_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/renderer_recovery_smoke.cpp
    ${ACECODE_DESKTOP_WEB_HOST_SOURCE})
set(ACECODE_WEBVIEW_HEALTH_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/webview_health_smoke.cpp
    ${ACECODE_DESKTOP_WEB_HOST_SOURCE})
set(ACECODE_WINDOW_FULLSCREEN_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/window_fullscreen_smoke.cpp
    ${ACECODE_DESKTOP_WEB_HOST_SOURCE})
set(ACECODE_WINDOWS_FILE_DROP_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/windows_file_drop_smoke.cpp)
set(ACECODE_AGENT_BROWSER_POINTER_DEMO_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/agent_browser_pointer_demo.cpp
    ${ACECODE_AGENT_BROWSER_HOST_SOURCE}
    ${ACECODE_BROWSER_CDP_SOURCE}
    ${ACECODE_BROWSER_POINTER_SOURCE})
set(ACECODE_AGENT_BROWSER_HOST_MAC_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/agent_browser_host_mac_smoke.mm
    ${ACECODE_AGENT_BROWSER_HOST_MAC_SOURCE}
    ${ACECODE_BROWSER_CDP_SOURCE})
set(ACECODE_MACOS_NOTIFICATION_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/macos_notification_smoke.mm)
set(ACECODE_IOS_SIMULATOR_VIEW_MAC_SMOKE_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/desktop/helpers/ios_simulator_view_mac_smoke.mm
    ${ACECODE_IOS_SIMULATOR_VIEW_MAC_SOURCE})

# 不按当前平台跳过校验：在 Windows configure 时也能发现 .mm 路径拼错。
acecode_require_sources("shared target source paths"
    ${ACECODE_MAIN_SOURCE}
    ${ACECODE_UPGRADE_MANIFEST_SOURCE}
    ${ACECODE_CHANNEL_BRIDGE_SOURCE}
    ${ACECODE_WINPTY_AGENT_LOCATION_SOURCE}
    ${ACECODE_DEEPIN_WINDOW_EFFECTS_SOURCE}
    ${ACECODE_DESKTOP_MAIN_SOURCE}
    ${ACECODE_DESKTOP_SPLASH_SOURCE}
    ${ACECODE_DESKTOP_WEB_HOST_SOURCE}
    ${ACECODE_DESKTOP_PANEL_WINDOW_MAC_SOURCE}
    ${ACECODE_DESKTOP_PET_SOURCE}
    ${ACECODE_DESKTOP_PET_MAC_SOURCE}
    ${ACECODE_DESKTOP_LINUX_SOURCE}
    ${ACECODE_AGENT_BROWSER_HOST_SOURCE}
    ${ACECODE_AGENT_BROWSER_HOST_MAC_SOURCE}
    ${ACECODE_AGENT_BROWSER_HOST_LINUX_SOURCE}
    ${ACECODE_IOS_SIMULATOR_VIEW_SOURCE}
    ${ACECODE_IOS_SIMULATOR_VIEW_MAC_SOURCE}
    ${ACECODE_IOS_SIMULATOR_VIEW_BRIDGE_SOURCE}
    ${ACECODE_BROWSER_CDP_SOURCE}
    ${ACECODE_BROWSER_POINTER_SOURCE}
    ${ACECODE_COMPUTER_USE_RUNTIME_SOURCE}
    ${ACECODE_COMPUTER_USE_AVAILABILITY_SOURCE}
    ${ACECODE_COMPUTER_USE_PROCESS_SOURCE}
    ${ACECODE_COMPUTER_USE_MAIN_SOURCE}
    ${ACECODE_COMPUTER_USE_MAC_MAIN_SOURCE}
    ${ACECODE_COMPUTER_USE_WINDOWS_SOURCES}
    ${ACECODE_COMPUTER_USE_MAC_SOURCES}
    ${ACECODE_COMPUTER_USE_LINUX_ALL_SOURCES}
    ${ACECODE_IOS_SIM_NATIVE_SOURCES}
    ${ACECODE_IOS_SIM_HELPER_SOURCES}
    ${ACECODE_NATIVE_BRIDGE_MAC_SOURCES}
    ${ACECODE_DESKTOP_OBJCXX_SOURCES}
    ${ACECODE_UPGRADE_MAC_SOURCE})
if(BUILD_TESTING)
    acecode_require_sources("opt-in smoke source paths"
        ${ACECODE_UPGRADE_RESTART_SMOKE_SOURCES}
        ${ACECODE_COMPUTER_USE_BROKER_FIXTURE_SOURCES}
        ${ACECODE_COMPUTER_USE_BROKER_SMOKE_SOURCES}
        ${ACECODE_COMPUTER_USE_NATIVE_SMOKE_SOURCES}
        ${ACECODE_COMPUTER_USE_NATIVE_MAC_SMOKE_SOURCES}
        ${ACECODE_AGENT_BROWSER_HOST_SMOKE_SOURCES}
        ${ACECODE_MICROPHONE_PERMISSION_SMOKE_SOURCES}
        ${ACECODE_MINI_PET_INPUT_SMOKE_SOURCES}
        ${ACECODE_WINDOWS_FILE_DROP_SMOKE_SOURCES}
        ${ACECODE_AGENT_BROWSER_POINTER_DEMO_SOURCES}
        ${ACECODE_AGENT_BROWSER_HOST_MAC_SMOKE_SOURCES}
        ${ACECODE_MACOS_NOTIFICATION_SMOKE_SOURCES}
        ${ACECODE_IOS_SIMULATOR_VIEW_MAC_SMOKE_SOURCES})
endif()
