# The fork uses relative includes, so an overlay containing just x11.hh would
# be bypassed. Keep a private header tree even for a shared FetchContent source.
function(acecode_prepare_chromium_headers source output)
    set(_x11 "webview/detail/platform/linux/chromium/x11.hh")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}/${_x11}")
    file(READ "${source}/${_x11}" _header)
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

    string(REPLACE "${_old_grab}" "${_new_grab}" _patched "${_header}")
    string(FIND "${_patched}" "${_new_grab}" _fixed)
    if(_fixed EQUAL -1 OR _patched MATCHES "XCB_BUTTON_INDEX_ANY")
        message(FATAL_ERROR
            "webview_chromium x11.hh changed. Update cmake/acecode_webview_chromium_patch.cmake")
    endif()

    file(GLOB_RECURSE _headers CONFIGURE_DEPENDS RELATIVE "${source}" "${source}/*")
    list(REMOVE_ITEM _headers "${_x11}")
    foreach(_file IN LISTS _headers)
        configure_file("${source}/${_file}" "${output}/${_file}" COPYONLY)
    endforeach()
    file(CONFIGURE OUTPUT "${output}/${_x11}" CONTENT "@_patched@" @ONLY)
endfunction()
