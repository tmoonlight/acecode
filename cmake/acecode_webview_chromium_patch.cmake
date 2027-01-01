# Applies the Linux Chromium webview source fix after FetchContent has fetched
# the pinned fork headers. Run by cmake/acecode_desktop.cmake on every configure;
# it only rewrites the file when the unpatched block is present.

if(NOT DEFINED ACECODE_WEBVIEW_X11_HEADER)
    message(FATAL_ERROR "ACECODE_WEBVIEW_X11_HEADER is required")
endif()

file(READ "${ACECODE_WEBVIEW_X11_HEADER}" _header)
set(_old_grab [==[    // Lets us know about clicks before the browser does.
    xcb_grab_button(x11.get(), 0, m_window, XCB_EVENT_MASK_BUTTON_PRESS,
                    XCB_GRAB_MODE_SYNC, XCB_GRAB_MODE_ASYNC, XCB_WINDOW_NONE,
                    XCB_CURSOR_NONE, XCB_BUTTON_INDEX_ANY, XCB_MOD_MASK_ANY);]==])
set(_new_grab [==[    // Lets us know about clicks before the browser does. Buttons 4-7 are
    // scrolling: grabbing them would turn each wheel notch's emulated scroll
    // button into a synchronous grab that freezes the pointer and drops the
    // XI2 valuator motion Chromium uses for scrolling.
    for (std::uint32_t button = XCB_BUTTON_INDEX_1;
         button <= XCB_BUTTON_INDEX_3; ++button) {
      xcb_grab_button(x11.get(), 0, m_window, XCB_EVENT_MASK_BUTTON_PRESS,
                      XCB_GRAB_MODE_SYNC, XCB_GRAB_MODE_ASYNC, XCB_WINDOW_NONE,
                      XCB_CURSOR_NONE, button, XCB_MOD_MASK_ANY);
    }]==])

if(_header MATCHES "XCB_BUTTON_INDEX_ANY, XCB_MOD_MASK_ANY")
    string(REPLACE "${_old_grab}" "${_new_grab}" _patched "${_header}")
    if(_patched STREQUAL "${_header}")
        message(FATAL_ERROR
            "webview_chromium x11.hh changed; update cmake/acecode_webview_chromium_patch.cmake")
    endif()
    file(WRITE "${ACECODE_WEBVIEW_X11_HEADER}" "${_patched}")
elseif(NOT _header MATCHES "button <= XCB_BUTTON_INDEX_3")
    message(FATAL_ERROR
        "webview_chromium x11.hh changed; update cmake/acecode_webview_chromium_patch.cmake")
endif()
