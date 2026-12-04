# 占位端口:不下载、不编译任何东西。
#
# curl 的 gssapi 特性依赖 krb5(见根目录 vcpkg.json,只在 macOS 打开),用来在代理
# 要求 Negotiate / Kerberos 认证时用当前登录的票据应答。macOS 自带 Kerberos 库,
# Safari 和系统自带的 curl 用的就是它,读得到系统登录后的票据;vcpkg 官方的 krb5 是
# 另一套实现,读不读得到系统票据没有验证过。所以这里只放一个 pkg-config 描述,让 curl
# 按它惯常的方式(pkg-config 模块 mit-krb5-gssapi)找到并链接系统那份。
#
# `-lgssapi_krb5 -lresolv` 与 curl 自己的 configure 在 macOS 上用的链接参数相同。
# 头文件在系统 SDK 的默认搜索路径里,不需要 Cflags。
if(NOT VCPKG_TARGET_IS_OSX)
    message(FATAL_ERROR
        "The krb5 overlay port only describes the Kerberos library that ships with macOS. "
        "Do not enable curl[gssapi] on other platforms without replacing this port.")
endif()

set(VCPKG_POLICY_EMPTY_INCLUDE_FOLDER enabled)

set(_acecode_krb5_pc [=[
Name: mit-krb5-gssapi
Description: Kerberos GSS-API library that ships with macOS
Version: system
Libs: -lgssapi_krb5 -lresolv
Cflags:
]=])

file(WRITE "${CURRENT_PACKAGES_DIR}/lib/pkgconfig/mit-krb5-gssapi.pc" "${_acecode_krb5_pc}")
if(NOT DEFINED VCPKG_BUILD_TYPE OR VCPKG_BUILD_TYPE STREQUAL "debug")
    file(WRITE "${CURRENT_PACKAGES_DIR}/debug/lib/pkgconfig/mit-krb5-gssapi.pc" "${_acecode_krb5_pc}")
endif()

file(WRITE "${CURRENT_PACKAGES_DIR}/share/${PORT}/copyright"
    "This package contains no third-party code. It refers to the Kerberos library that is part of macOS.\n")
