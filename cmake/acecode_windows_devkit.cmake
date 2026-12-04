# cmake/acecode_windows_devkit.cmake — Windows 预编译依赖包(devkit)。
# 用法与取舍见 docs/windows-devkit.md。
#
# 包里是 vcpkg 依赖编好的 DLL,加上其余要联网或额外工具才能得到的东西;使用方
# 只需要 MSVC 生成工具和 CMake。制作与使用共用本文件,包的结构只在这里定义:
#
#   使用  -DACECODE_DEVKIT_DIR=<包目录>(或同名环境变量)
#   制作  用 *-windows-devkit triplet 照常配置,并传
#         -DACECODE_DEVKIT_EXPORT_DIR=<输出目录>;入口 scripts/devkit/build_windows_devkit.bat
#
#   <包目录>/
#     devkit.cmake   清单:triplet、工具集与运行库版本、对应的依赖版本
#     vcpkg/         工具链文件 + installed/<triplet>(头文件、导入库、DLL、CMake 配置)
#     src/           winpty、webview、WebView2 SDK(原本由 FetchContent 联网拉取)
#     generated/     预先生成的网页资源与桌宠源文件(原本要 pnpm / Python)
#     redist/        VC 运行库 DLL(使用方工具集比包旧时拷到 exe 旁)

set(ACECODE_DEVKIT_FORMAT 1)

# ── 使用:project() 之前 ────────────────────────────────────────────────

# 必须在第一个 project() 之前调用:工具链文件和 triplet 之后就改不了了。
macro(acecode_devkit_preconfigure)
    set(ACECODE_DEVKIT_DIR "" CACHE PATH
        "Prebuilt Windows dependency kit to build against (docs/windows-devkit.md)")
    # 环境变量只对还没配置成功过的构建目录生效:已有的目录保持原来的依赖方式,
    # 失败的那次配置留下的空值也不挡住下一次。
    if(NOT ACECODE_DEVKIT_DIR AND NOT "$ENV{ACECODE_DEVKIT_DIR}" STREQUAL ""
       AND NOT DEFINED CACHE{CMAKE_PROJECT_NAME})
        set(ACECODE_DEVKIT_DIR "$ENV{ACECODE_DEVKIT_DIR}" CACHE PATH
            "Prebuilt Windows dependency kit to build against (docs/windows-devkit.md)" FORCE)
    endif()
    set(ACECODE_DEVKIT_EXPORT_DIR "" CACHE PATH
        "Export this configuration's third-party dependencies as a dependency kit")
    option(ACECODE_DEVKIT_REQUIRED "Fail when ACECODE_DEVKIT_DIR is not set" OFF)
    option(ACECODE_DEVKIT_ALLOW_STALE
        "Build against a kit made for other third-party versions" OFF)
    set(ACECODE_DEVKIT_ROOT "")
    if(ACECODE_DEVKIT_DIR)
        _acecode_devkit_activate()
    elseif(ACECODE_DEVKIT_REQUIRED)
        message(FATAL_ERROR
            "Set ACECODE_DEVKIT_DIR (cache variable or environment variable) to the "
            "unpacked dependency kit. See docs/windows-devkit.md.")
    endif()
endmacro()

macro(_acecode_devkit_activate)
    if(NOT CMAKE_HOST_WIN32)
        message(FATAL_ERROR "ACECODE_DEVKIT_DIR is a Windows-only build mode.")
    endif()
    if(ACECODE_DEVKIT_EXPORT_DIR)
        message(FATAL_ERROR
            "ACECODE_DEVKIT_DIR (use a kit) and ACECODE_DEVKIT_EXPORT_DIR (make a kit) "
            "cannot be combined.")
    endif()
    get_filename_component(ACECODE_DEVKIT_ROOT "${ACECODE_DEVKIT_DIR}" ABSOLUTE)
    if(NOT EXISTS "${ACECODE_DEVKIT_ROOT}/devkit.cmake")
        message(FATAL_ERROR
            "ACECODE_DEVKIT_DIR is not a dependency kit (devkit.cmake is missing): "
            "${ACECODE_DEVKIT_ROOT}")
    endif()
    include("${ACECODE_DEVKIT_ROOT}/devkit.cmake")
    if(NOT "${ACECODE_DEVKIT_KIT_FORMAT}" STREQUAL "${ACECODE_DEVKIT_FORMAT}")
        message(FATAL_ERROR
            "Dependency kit format ${ACECODE_DEVKIT_KIT_FORMAT} is not the format "
            "${ACECODE_DEVKIT_FORMAT} this source tree reads. Rebuild the kit.")
    endif()

    # 工具链文件定了就不能换。换依赖方式或换一份包都要用新的构建目录,否则 CMake
    # 沿用旧缓存,报出来的是 vcpkg 内部的错,看不出原因。
    string(TOLOWER "${ACECODE_DEVKIT_ROOT}" _acecode_devkit_key)
    if(DEFINED CACHE{CMAKE_PROJECT_NAME}
       AND NOT "$CACHE{ACECODE_DEVKIT_CONFIGURED_KEY}" STREQUAL "${_acecode_devkit_key}")
        message(FATAL_ERROR
            "This build directory was configured without this dependency kit. "
            "Use a new build directory (or delete this one): ${CMAKE_BINARY_DIR}")
    endif()
    set(ACECODE_DEVKIT_CONFIGURED_KEY "${_acecode_devkit_key}" CACHE INTERNAL "")

    set(_acecode_devkit_toolchain
        "${ACECODE_DEVKIT_ROOT}/vcpkg/scripts/buildsystems/vcpkg.cmake")
    if(DEFINED CMAKE_TOOLCHAIN_FILE)
        get_filename_component(_acecode_devkit_given "${CMAKE_TOOLCHAIN_FILE}" ABSOLUTE)
        string(TOLOWER "${_acecode_devkit_given}" _acecode_devkit_given)
        string(TOLOWER "${_acecode_devkit_toolchain}" _acecode_devkit_expected)
        if(NOT _acecode_devkit_given STREQUAL _acecode_devkit_expected)
            message(FATAL_ERROR
                "The dependency kit brings its own toolchain file; do not pass "
                "CMAKE_TOOLCHAIN_FILE (or a vcpkg preset) together with ACECODE_DEVKIT_DIR.")
        endif()
    endif()

    # 包里带的 vcpkg 工具链:非清单模式下它不调用 vcpkg.exe,只负责让 find_package
    # 找到包里的库,行为与平时用 vcpkg 配置时一致。
    set(CMAKE_TOOLCHAIN_FILE "${_acecode_devkit_toolchain}" CACHE FILEPATH "" FORCE)
    set(VCPKG_TARGET_TRIPLET "${ACECODE_DEVKIT_KIT_TRIPLET}" CACHE STRING "" FORCE)
    set(VCPKG_INSTALLED_DIR "${ACECODE_DEVKIT_ROOT}/vcpkg/installed" CACHE PATH "" FORCE)
    set(VCPKG_MANIFEST_MODE OFF CACHE BOOL "" FORCE)
    # DLL 由 acecode_devkit_deploy_runtime() 拷贝,原因见那里。
    set(VCPKG_APPLOCAL_DEPS OFF CACHE BOOL "" FORCE)

    # 其余原本要联网的源码,同样指到包里。
    set(FETCHCONTENT_FULLY_DISCONNECTED ON CACHE BOOL "" FORCE)
    set(FETCHCONTENT_SOURCE_DIR_WINPTY_UPSTREAM
        "${ACECODE_DEVKIT_ROOT}/src/winpty" CACHE PATH "" FORCE)
    set(FETCHCONTENT_SOURCE_DIR_WEBVIEW
        "${ACECODE_DEVKIT_ROOT}/src/webview" CACHE PATH "" FORCE)
    set(FETCHCONTENT_SOURCE_DIR_MICROSOFT_WEB_WEBVIEW2
        "${ACECODE_DEVKIT_ROOT}/src/webview2" CACHE PATH "" FORCE)
endmacro()

# ── 使用:project() 之后 ────────────────────────────────────────────────

# project() 之后、任何 find_package 之前调用。
macro(acecode_devkit_configure)
    if(ACECODE_DEVKIT_ROOT)
        if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
            message(FATAL_ERROR
                "The dependency kit holds MSVC binaries; ${CMAKE_CXX_COMPILER_ID} cannot use it.")
        endif()
        if(NOT "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}" STREQUAL "${ACECODE_DEVKIT_KIT_ARCH}")
            message(FATAL_ERROR
                "The dependency kit is ${ACECODE_DEVKIT_KIT_ARCH} but the compiler targets "
                "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}. Use the matching Native Tools prompt, "
                "or pass -A ${ACECODE_DEVKIT_KIT_ARCH} with a Visual Studio generator.")
        endif()
        _acecode_devkit_vcpkg_inputs(_acecode_devkit_inputs)
        _acecode_devkit_check_inputs(${_acecode_devkit_inputs})
        _acecode_devkit_collect_runtime()
        # 包里有预先生成的网页资源和桌宠源文件,没有 Python 也能配置。
        set(ACECODE_PYTHON_REQUIRED "")
        message(STATUS "[acecode] dependency kit ${ACECODE_DEVKIT_ROOT} "
            "(${ACECODE_DEVKIT_KIT_TRIPLET}, built with MSVC ${ACECODE_DEVKIT_KIT_TOOLSET}, "
            "source ${ACECODE_DEVKIT_KIT_SOURCE})")
    endif()
    if(ACECODE_DEVKIT_ROOT OR "${VCPKG_TARGET_TRIPLET}" MATCHES "-windows-devkit$")
        # 依赖是用动态运行库的 DLL,本体的每个目标都要一致,否则 std::string 这类
        # 对象会在一个模块的堆上分配、在另一个模块的堆上释放。
        set(ACECODE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
        # 包里只有 Release 一套,Debug 也链它(其余配置由 vcpkg 工具链映射)。
        set(CMAKE_MAP_IMPORTED_CONFIG_DEBUG Release)
    endif()
endmacro()

# 19.39.x 的编译器对应 14.39 工具集。
function(_acecode_devkit_toolset out_var)
    if(NOT CMAKE_CXX_COMPILER_VERSION MATCHES "^([0-9]+)\\.([0-9]+)")
        message(FATAL_ERROR "Unexpected MSVC version: ${CMAKE_CXX_COMPILER_VERSION}")
    endif()
    math(EXPR _major "${CMAKE_MATCH_1} - 5")
    set(${out_var} "${_major}.${CMAKE_MATCH_2}" PARENT_SCOPE)
endfunction()

# 要拷到每个 exe 旁边的文件。VC 运行库只在使用方工具集比包旧时才带上:那时系统里
# 装的运行库可能比 DLL 需要的旧。使用方更新时不能带,exe 旁的旧运行库会盖住系统里
# 更新的那份。
macro(_acecode_devkit_collect_runtime)
    file(GLOB ACECODE_DEVKIT_RUNTIME_FILES
        "${ACECODE_DEVKIT_ROOT}/vcpkg/installed/${ACECODE_DEVKIT_KIT_TRIPLET}/bin/*.dll")
    _acecode_devkit_toolset(_acecode_devkit_toolset_version)
    if(_acecode_devkit_toolset_version VERSION_LESS "${ACECODE_DEVKIT_KIT_TOOLSET}"
       AND NOT "${ACECODE_DEVKIT_KIT_CRT}" VERSION_LESS _acecode_devkit_toolset_version)
        file(GLOB _acecode_devkit_redist "${ACECODE_DEVKIT_ROOT}/redist/*.dll")
        list(APPEND ACECODE_DEVKIT_RUNTIME_FILES ${_acecode_devkit_redist})
        message(STATUS "[acecode] this compiler (MSVC ${_acecode_devkit_toolset_version}) is "
            "older than the kit's (MSVC ${ACECODE_DEVKIT_KIT_TOOLSET}); the kit's VC runtime "
            "${ACECODE_DEVKIT_KIT_CRT} is copied next to each executable")
    endif()
endmacro()

# 用包里预先生成的源文件,代替要 pnpm / Python 才能生成的那份。
function(acecode_devkit_use_pregenerated name out_file)
    set(_source "${ACECODE_DEVKIT_ROOT}/generated/${name}")
    if(NOT EXISTS "${_source}")
        message(FATAL_ERROR
            "The dependency kit has no pregenerated ${name}. Install Python 3 or rebuild the kit.")
    endif()
    configure_file("${_source}" "${out_file}" COPYONLY)
    message(STATUS "[acecode] using the kit's pregenerated ${name}")
endfunction()

# 把包里的 DLL 拷到当前目录每个可执行目标旁边。每个定义了可执行目标的目录在结尾
# 调一次(add_custom_command(TARGET) 只能用于本目录创建的目标)。
# 不用 vcpkg 自带的 applocal:那是 PowerShell 脚本,组策略限制脚本执行的机器上
# 每次链接都会失败。也不用 $<TARGET_RUNTIME_DLLS>:Find 模块找到的 zlib / bz2
# 不带 DLL 位置。
function(acecode_devkit_deploy_runtime)
    if(NOT ACECODE_DEVKIT_ROOT)
        return()
    endif()
    get_property(_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_target IN LISTS _targets)
        get_target_property(_type ${_target} TYPE)
        if(_type STREQUAL "EXECUTABLE")
            add_custom_command(TARGET ${_target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${ACECODE_DEVKIT_RUNTIME_FILES} "$<TARGET_FILE_DIR:${_target}>"
                VERBATIM)
        endif()
    endforeach()
endfunction()

# 根 CMakeLists.txt 结尾调用,此时各第三方源码的版本变量都已定义。
function(acecode_devkit_finalize)
    if(ACECODE_DEVKIT_ROOT)
        _acecode_devkit_source_inputs(_inputs)
        _acecode_devkit_check_inputs(${_inputs})
        acecode_devkit_deploy_runtime()
    elseif(ACECODE_DEVKIT_EXPORT_DIR)
        _acecode_devkit_export()
    endif()
endfunction()

# ── 包与源码是否对得上 ──────────────────────────────────────────────────
# 包里的库是按制作时的依赖版本编的。源码这边升了依赖而包没换,症状是编译报某个
# 成员不存在而头文件里明明有,很难看出原因,所以配置期直接比对。

# 把 vcpkg 的依赖数组写成 "cpr,curl+websockets,zlib" 这种固定形式。只取名字和特性,
# 自己拼:不同版本的 CMake 把 JSON 排版成什么样不一样,不能拿它的输出去比;
# 改描述文字、调顺序、升 ACECode 自己的版本号也都不算依赖变了。
function(_acecode_devkit_dependency_names json out_var)
    set(_names)
    string(JSON _count LENGTH "${json}")
    if(_count GREATER 0)
        math(EXPR _last "${_count} - 1")
        foreach(_index RANGE ${_last})
            string(JSON _type TYPE "${json}" ${_index})
            if(_type STREQUAL "STRING")
                string(JSON _name GET "${json}" ${_index})
            else()
                # 只给别的系统用的依赖或特性不进 Windows 包,不参与比对(例:curl 的 gssapi
                # 只在 macOS 打开)。只认明确不含 Windows 的写法,其余照常比对。
                string(JSON _platform ERROR_VARIABLE _error GET "${json}" ${_index} platform)
                if(_error STREQUAL "NOTFOUND" AND _platform MATCHES "^(osx|linux|!windows)$")
                    continue()
                endif()
                string(JSON _name GET "${json}" ${_index} name)
                string(JSON _features ERROR_VARIABLE _error GET "${json}" ${_index} features)
                if(_error STREQUAL "NOTFOUND")
                    _acecode_devkit_dependency_names("${_features}" _features)
                    string(REPLACE "," "+" _features "${_features}")
                    string(APPEND _name "+${_features}")
                endif()
            endif()
            list(APPEND _names "${_name}")
        endforeach()
    endif()
    list(SORT _names)
    string(REPLACE ";" "," _names "${_names}")
    set(${out_var} "${_names}" PARENT_SCOPE)
endfunction()

function(_acecode_devkit_vcpkg_inputs out_var)
    file(READ "${CMAKE_SOURCE_DIR}/vcpkg.json" _manifest)
    string(JSON _dependencies GET "${_manifest}" dependencies)
    _acecode_devkit_dependency_names("${_dependencies}" _names)
    set(_inputs "vcpkg-dependencies=${_names}")
    string(JSON _features ERROR_VARIABLE _error GET "${_manifest}" features)
    if(_error STREQUAL "NOTFOUND")
        string(JSON _count LENGTH "${_features}")
        if(_count GREATER 0)
            math(EXPR _last "${_count} - 1")
            foreach(_index RANGE ${_last})
                string(JSON _feature MEMBER "${_features}" ${_index})
                set(_names "")
                string(JSON _dependencies ERROR_VARIABLE _error
                    GET "${_features}" "${_feature}" dependencies)
                if(_error STREQUAL "NOTFOUND")
                    _acecode_devkit_dependency_names("${_dependencies}" _names)
                endif()
                list(APPEND _inputs "vcpkg-feature-${_feature}=${_names}")
            endforeach()
        endif()
    endif()
    file(READ "${CMAKE_SOURCE_DIR}/vcpkg-configuration.json" _configuration)
    string(JSON _baseline GET "${_configuration}" default-registry baseline)
    # ftxui 子模块每次变更都要求同步升 port-version,所以它能代表子模块的提交。
    file(READ "${CMAKE_SOURCE_DIR}/ports/ftxui/vcpkg.json" _ftxui)
    string(JSON _ftxui_version GET "${_ftxui}" version-semver)
    string(JSON _ftxui_port GET "${_ftxui}" port-version)
    set(${out_var}
        ${_inputs}
        "vcpkg-baseline=${_baseline}"
        "ftxui-port=${_ftxui_version}-${_ftxui_port}"
        PARENT_SCOPE)
endfunction()

function(_acecode_devkit_source_inputs out_var)
    set(${out_var}
        "winpty=${ACECODE_WINPTY_VERSION}"
        "webview=${ACECODE_WEBVIEW_VERSION}"
        "webview2-sdk=${ACECODE_WEBVIEW2_SDK_VERSION}"
        PARENT_SCOPE)
endfunction()

function(_acecode_devkit_check_inputs)
    set(_stale)
    foreach(_input IN LISTS ARGN)
        if(NOT _input IN_LIST ACECODE_DEVKIT_KIT_INPUTS)
            list(APPEND _stale "${_input}")
        endif()
    endforeach()
    if(NOT _stale)
        return()
    endif()
    string(REPLACE ";" "\n    " _wanted "${_stale}")
    string(REPLACE ";" "\n    " _provided "${ACECODE_DEVKIT_KIT_INPUTS}")
    set(_message
        "The dependency kit was made for other third-party versions.\n"
        "  This source tree needs:\n    ${_wanted}\n"
        "  The kit provides:\n    ${_provided}\n"
        "Rebuild the kit with scripts/devkit/build_windows_devkit.bat, or pass "
        "-DACECODE_DEVKIT_ALLOW_STALE=ON to try this one anyway.")
    if(ACECODE_DEVKIT_ALLOW_STALE)
        message(WARNING ${_message})
    else()
        message(FATAL_ERROR ${_message})
    endif()
endfunction()

# ── 制作 ────────────────────────────────────────────────────────────────

# 从 PE 头读链接器版本,得到这个 DLL 实际由哪个工具集编出("14.39")。
# 不用 dumpbin:它的输出跟着 VS 的界面语言走。
function(_acecode_devkit_linker_version file out_var)
    file(READ "${file}" _offset OFFSET 60 LIMIT 4 HEX)
    string(REGEX REPLACE "^(..)(..)(..)(..)$" "0x\\4\\3\\2\\1" _offset "${_offset}")
    math(EXPR _offset "${_offset} + 26")
    file(READ "${file}" _version OFFSET ${_offset} LIMIT 2 HEX)
    string(REGEX REPLACE "^(..)(..)$" "0x\\1;0x\\2" _version "${_version}")
    list(GET _version 0 _major)
    list(GET _version 1 _minor)
    math(EXPR _major "${_major}")
    math(EXPR _minor "${_minor}")
    set(${out_var} "${_major}.${_minor}" PARENT_SCOPE)
endfunction()

function(_acecode_devkit_export)
    # 包必须是完整的一份:缺哪样,使用方都会在配置期失败。
    if(NOT MSVC OR NOT "${VCPKG_TARGET_TRIPLET}" MATCHES "-windows-devkit$")
        message(FATAL_ERROR
            "ACECODE_DEVKIT_EXPORT_DIR needs MSVC, the vcpkg toolchain and a "
            "*-windows-devkit triplet (cmake/vcpkg-triplets).")
    endif()
    if(NOT ACECODE_BUILD_DESKTOP OR NOT BUILD_TESTING)
        message(FATAL_ERROR
            "Configure with -DACECODE_BUILD_DESKTOP=ON -DBUILD_TESTING=ON "
            "-DVCPKG_MANIFEST_FEATURES=tests so the kit also covers the desktop shell and tests.")
    endif()
    if(NOT EXISTS "${CMAKE_SOURCE_DIR}/web/dist/index.html")
        message(FATAL_ERROR "Run `pnpm install && pnpm build` inside web/ before making a kit.")
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)

    get_filename_component(_out "${ACECODE_DEVKIT_EXPORT_DIR}" ABSOLUTE)
    # 只覆盖以前导出的包,别的非空目录不碰。
    file(GLOB _existing "${_out}/*")
    if(_existing AND NOT EXISTS "${_out}/.acecode-devkit")
        message(FATAL_ERROR
            "ACECODE_DEVKIT_EXPORT_DIR is not empty and is not a dependency kit: ${_out}")
    endif()
    file(REMOVE_RECURSE "${_out}")
    file(WRITE "${_out}/.acecode-devkit" "")
    message(STATUS "[acecode] exporting dependency kit to ${_out}")

    get_filename_component(_vcpkg_root "${CMAKE_TOOLCHAIN_FILE}/../../.." ABSOLUTE)
    set(_installed "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
    file(COPY "${_vcpkg_root}/scripts/buildsystems/vcpkg.cmake"
        DESTINATION "${_out}/vcpkg/scripts/buildsystems")
    file(COPY "${_vcpkg_root}/LICENSE.txt" DESTINATION "${_out}/vcpkg")
    file(WRITE "${_out}/vcpkg/.vcpkg-root" "")
    file(COPY "${_installed}" DESTINATION "${_out}/vcpkg/installed")
    set(_kit_installed "${_out}/vcpkg/installed/${VCPKG_TARGET_TRIPLET}")

    FetchContent_GetProperties(winpty_upstream SOURCE_DIR _winpty)
    FetchContent_GetProperties(webview SOURCE_DIR _webview)
    # WebView2 SDK 从头文件目录反推:重新配置时 webview 直接用缓存的路径,不再经过 FetchContent。
    get_filename_component(_webview2 "${MSWebView2_INCLUDE_DIR}/../../.." ABSOLUTE)
    foreach(_source IN ITEMS "${_winpty}" "${_webview}" "${_webview2}/build/native/include")
        if(NOT IS_DIRECTORY "${_source}")
            message(FATAL_ERROR "A fetched third-party source tree is missing: ${_source}")
        endif()
    endforeach()
    file(COPY "${_winpty}/" DESTINATION "${_out}/src/winpty" PATTERN ".git" EXCLUDE)
    file(COPY "${_webview}/" DESTINATION "${_out}/src/webview" PATTERN ".git" EXCLUDE)
    # WebView2 SDK 是整个 nuget 包,只留本机架构用得到的部分。
    file(COPY "${_webview2}/build/native/include"
        "${_webview2}/build/native/${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}"
        DESTINATION "${_out}/src/webview2/build/native")
    file(COPY "${_webview2}/LICENSE.txt" "${_webview2}/NOTICE.txt"
        DESTINATION "${_out}/src/webview2")

    file(COPY "${CMAKE_BINARY_DIR}/generated/static_assets_data.cpp"
        DESTINATION "${_out}/generated")
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/embed_desktop_pet.py"
            --root "${CMAKE_SOURCE_DIR}/assets/desktop_pet"
            --output "${_out}/generated/classic_pet_embedded.cpp"
        RESULT_VARIABLE _result OUTPUT_QUIET)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "embed_desktop_pet.py failed")
    endif()

    # VC 运行库取当前开发者命令行所属 VS 的那份。不用 InstallRequiredSystemLibraries:
    # 工具集比 CMake 新时,它会退而拿机器上另一个 VS 的旧运行库。
    file(TO_CMAKE_PATH "$ENV{VCToolsRedistDir}" _redist)
    file(GLOB _crt_files
        "${_redist}/${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}/Microsoft.VC*.CRT/*.dll")
    if(NOT _crt_files OR NOT "${_redist}" MATCHES "/([0-9]+\\.[0-9]+\\.[0-9]+)/?$")
        message(FATAL_ERROR
            "No VC runtime under VCToolsRedistDir (${_redist}). Make the kit from a Visual "
            "Studio developer prompt, e.g. with scripts/devkit/build_windows_devkit.bat.")
    endif()
    set(_kit_crt "${CMAKE_MATCH_1}")
    file(COPY ${_crt_files} DESTINATION "${_out}/redist")

    # Ninja 一并带上,一键脚本只用它:使用方的 CMake 不必认识那台机器上的 VS 版本,
    # 只要命令行里有编译器。
    find_program(ACECODE_DEVKIT_NINJA ninja)
    if(NOT ACECODE_DEVKIT_NINJA)
        message(FATAL_ERROR
            "ninja was not found. The kit must bring one; install the Visual Studio "
            "component \"C++ CMake tools for Windows\" or put ninja on PATH.")
    endif()
    file(COPY "${ACECODE_DEVKIT_NINJA}" DESTINATION "${_out}/tools")
    # 再分发要附许可证正文。仓库里那份 Apache-2.0 开头带着别的项目的版权行,只取正文。
    file(READ "${CMAKE_SOURCE_DIR}/LICENSES/Apache-2.0.txt" _license)
    string(FIND "${_license}" "Apache License" _position)
    if(_position EQUAL -1)
        message(FATAL_ERROR "LICENSES/Apache-2.0.txt no longer holds the license text")
    endif()
    string(SUBSTRING "${_license}" ${_position} -1 _license)
    file(WRITE "${_out}/tools/ninja-LICENSE.txt"
        "ninja.exe is the Ninja build system, https://ninja-build.org,\n"
        "distributed under the Apache License 2.0:\n\n${_license}")

    # 包由哪个工具集编出,以产物为准:vcpkg 自己挑 VS,可能不是当前命令行这一个。
    file(GLOB _dlls "${_kit_installed}/bin/*.dll")
    set(_kit_toolset)
    foreach(_dll IN LISTS _dlls)
        _acecode_devkit_linker_version("${_dll}" _version)
        if(NOT _kit_toolset)
            set(_kit_toolset "${_version}")
        elseif(NOT _version STREQUAL _kit_toolset)
            message(FATAL_ERROR
                "The kit's DLLs come from different toolsets (MSVC ${_kit_toolset} and "
                "${_version}); clear the vcpkg binary cache for this triplet and retry.")
        endif()
    endforeach()
    _acecode_devkit_toolset(_toolset)
    if(NOT _kit_toolset STREQUAL _toolset)
        message(FATAL_ERROR
            "vcpkg built the libraries with MSVC ${_kit_toolset} but this prompt is MSVC "
            "${_toolset}, so the bundled VC runtime would not match. Run from the developer "
            "prompt of the Visual Studio that vcpkg uses (VCPKG_VISUAL_STUDIO_PATH).")
    endif()
    if(NOT EXISTS "${_kit_installed}/bin/ftxui-component.dll")
        message(WARNING
            "ftxui was built as a static library; this kit only links with MSVC "
            "${_kit_toolset} or newer.")
    endif()

    # 换机器、换盘符解压后还要能用:包里的 CMake 配置不应写死本机路径。
    file(GLOB_RECURSE _texts "${_kit_installed}/*.cmake" "${_kit_installed}/*.pc")
    set(_pinned)
    foreach(_text IN LISTS _texts)
        file(READ "${_text}" _content)
        string(TOLOWER "${_content}" _content)
        foreach(_local IN ITEMS "${VCPKG_INSTALLED_DIR}" "${_vcpkg_root}" "${CMAKE_SOURCE_DIR}")
            string(TOLOWER "${_local}" _local)
            string(FIND "${_content}" "${_local}" _position)
            if(NOT _position EQUAL -1)
                list(APPEND _pinned "${_text}")
                break()
            endif()
        endforeach()
    endforeach()
    if(_pinned)
        string(REPLACE ";" "\n  " _pinned "${_pinned}")
        message(FATAL_ERROR "These kit files contain paths of this machine:\n  ${_pinned}")
    endif()

    _acecode_devkit_vcpkg_inputs(_vcpkg_inputs)
    _acecode_devkit_source_inputs(_source_inputs)
    string(REPLACE ";" "\"\n    \"" _inputs "${_vcpkg_inputs};${_source_inputs}")
    string(TIMESTAMP _date "%Y-%m-%d" UTC)
    file(WRITE "${_out}/devkit.cmake"
        "# ACECode Windows dependency kit, see docs/windows-devkit.md.\n"
        "# Generated by cmake/acecode_windows_devkit.cmake; do not edit.\n"
        "set(ACECODE_DEVKIT_KIT_FORMAT ${ACECODE_DEVKIT_FORMAT})\n"
        "set(ACECODE_DEVKIT_KIT_TRIPLET \"${VCPKG_TARGET_TRIPLET}\")\n"
        "set(ACECODE_DEVKIT_KIT_ARCH \"${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}\")\n"
        "set(ACECODE_DEVKIT_KIT_TOOLSET \"${_kit_toolset}\")\n"
        "set(ACECODE_DEVKIT_KIT_CRT \"${_kit_crt}\")\n"
        "set(ACECODE_DEVKIT_KIT_SOURCE \"${ACECODE_BUILD_VERSION}\")\n"
        "set(ACECODE_DEVKIT_KIT_DATE \"${_date}\")\n"
        "set(ACECODE_DEVKIT_KIT_INPUTS\n    \"${_inputs}\")\n")
    file(WRITE "${_out}/README.txt"
        "ACECode Windows dependency kit (${VCPKG_TARGET_TRIPLET}, MSVC ${_kit_toolset}, "
        "source ${ACECODE_BUILD_VERSION}, ${_date}).\n\n"
        "Unpack it next to the ACECode source tree, then run scripts\\devkit\\ace.cmd in the\n"
        "source tree. Details: docs\\windows-devkit.md in the source tree.\n")
    list(LENGTH _dlls _dll_count)
    message(STATUS "[acecode] dependency kit ready: ${_dll_count} DLLs, MSVC ${_kit_toolset}, "
        "VC runtime ${_kit_crt}")
endfunction()
