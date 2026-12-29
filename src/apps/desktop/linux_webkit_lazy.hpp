#pragma once

// 用 WebKitGTK,但不链接它:只有真的靠它显示界面时才加载。界面用 Chromium 显示时,
// 链接着的 WebKitGTK 连同它的依赖(GStreamer、LLVM……)会白占二十多兆。
//
// 代替 <webkit2/webkit2.h> 包含;要用 webview 库时放在 <webview/webview.h> 前面。
// 后面照常写 WebKitGTK 的函数名,由宏转成运行时查找。用到新函数时在下面加一行,
// 漏加会在链接时报错。

#ifdef WEBVIEW_H
#  error "linux_webkit_lazy.hpp has to come before webview/webview.h"
#endif

#include <webkit2/webkit2.h>

namespace acecode::desktop {

// 加载系统的 WebKitGTK;没装返回 false。调用任何 WebKitGTK 函数之前必须先成功。
bool load_webkitgtk();
bool webkitgtk_loaded();
void* webkitgtk_function(const char* name);

} // namespace acecode::desktop

#define ACECODE_WEBKITGTK(name) \
    (reinterpret_cast<decltype(&::name)>(::acecode::desktop::webkitgtk_function(#name)))

#define jsc_value_to_string ACECODE_WEBKITGTK(jsc_value_to_string)
#define webkit_get_major_version ACECODE_WEBKITGTK(webkit_get_major_version)
#define webkit_get_micro_version ACECODE_WEBKITGTK(webkit_get_micro_version)
#define webkit_get_minor_version ACECODE_WEBKITGTK(webkit_get_minor_version)
#define webkit_javascript_result_get_js_value ACECODE_WEBKITGTK(webkit_javascript_result_get_js_value)
#define webkit_permission_request_allow ACECODE_WEBKITGTK(webkit_permission_request_allow)
#define webkit_permission_request_deny ACECODE_WEBKITGTK(webkit_permission_request_deny)
#define webkit_settings_set_enable_developer_extras \
    ACECODE_WEBKITGTK(webkit_settings_set_enable_developer_extras)
#define webkit_settings_set_enable_write_console_messages_to_stdout \
    ACECODE_WEBKITGTK(webkit_settings_set_enable_write_console_messages_to_stdout)
#define webkit_settings_set_javascript_can_access_clipboard \
    ACECODE_WEBKITGTK(webkit_settings_set_javascript_can_access_clipboard)
#define webkit_user_content_manager_add_script ACECODE_WEBKITGTK(webkit_user_content_manager_add_script)
#define webkit_user_content_manager_register_script_message_handler \
    ACECODE_WEBKITGTK(webkit_user_content_manager_register_script_message_handler)
#define webkit_user_content_manager_remove_all_scripts \
    ACECODE_WEBKITGTK(webkit_user_content_manager_remove_all_scripts)
#define webkit_user_media_permission_is_for_audio_device \
    ACECODE_WEBKITGTK(webkit_user_media_permission_is_for_audio_device)
#define webkit_user_media_permission_is_for_video_device \
    ACECODE_WEBKITGTK(webkit_user_media_permission_is_for_video_device)
#define webkit_user_media_permission_request_get_type \
    ACECODE_WEBKITGTK(webkit_user_media_permission_request_get_type)
#define webkit_user_script_new ACECODE_WEBKITGTK(webkit_user_script_new)
#define webkit_user_script_ref ACECODE_WEBKITGTK(webkit_user_script_ref)
#define webkit_user_script_unref ACECODE_WEBKITGTK(webkit_user_script_unref)
#define webkit_web_view_evaluate_javascript ACECODE_WEBKITGTK(webkit_web_view_evaluate_javascript)
#define webkit_web_view_get_settings ACECODE_WEBKITGTK(webkit_web_view_get_settings)
#define webkit_web_view_get_type ACECODE_WEBKITGTK(webkit_web_view_get_type)
#define webkit_web_view_get_uri ACECODE_WEBKITGTK(webkit_web_view_get_uri)
#define webkit_web_view_get_user_content_manager \
    ACECODE_WEBKITGTK(webkit_web_view_get_user_content_manager)
#define webkit_web_view_get_zoom_level ACECODE_WEBKITGTK(webkit_web_view_get_zoom_level)
#define webkit_web_view_load_html ACECODE_WEBKITGTK(webkit_web_view_load_html)
#define webkit_web_view_load_uri ACECODE_WEBKITGTK(webkit_web_view_load_uri)
#define webkit_web_view_new ACECODE_WEBKITGTK(webkit_web_view_new)
#define webkit_web_view_run_javascript ACECODE_WEBKITGTK(webkit_web_view_run_javascript)
#define webkit_web_view_set_zoom_level ACECODE_WEBKITGTK(webkit_web_view_set_zoom_level)
