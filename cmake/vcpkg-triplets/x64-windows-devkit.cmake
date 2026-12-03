# Windows 预编译依赖包专用 triplet,说明见 docs/windows-devkit.md。
#
# 与内置 x64-windows 的两处差别:
#   1. 只编 Release 一套。使用方的 Debug / RelWithDebInfo 都链这一套:调试版
#      运行库不允许再分发,而且必须与编出 DLL 的工具集版本对得上,带出去也用不了。
#   2. 放开 ftxui 的动态库构建(ports/ftxui 默认只出静态库)。静态库被更旧的
#      工具集链接时会缺 STL 内部符号,DLL 没有这个问题。
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE dynamic)
set(VCPKG_BUILD_TYPE release)
set(ACECODE_FTXUI_ALLOW_SHARED ON)
