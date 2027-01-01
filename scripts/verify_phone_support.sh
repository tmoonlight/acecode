#!/usr/bin/env bash
# 正式包都带手机连接(acecode daemon pair 与侧栏的手机图标)。漏编时程序照样能跑,只是悄悄少了这些,
# 所以编完就到程序里找特征。用法:verify_phone_support.sh <构建目录> [true|false 有没有桌面版]
set -euo pipefail
build="$1"
desktop="${2:-true}"

require() {
  if [ ! -f "$1" ]; then
    echo "::error::找不到要检查的程序: $1"
    exit 1
  fi
  if ! grep -aqF "$2" "$1"; then
    echo "::error::$1 没有编入手机连接,检查 ACECODE_ENABLE_MOBILE_REMOTE"
    exit 1
  fi
  echo "$1: 带手机连接"
}

suffix=
[ -f "$build/acecode.exe" ] && suffix=.exe
host=/mobile/v1                  # 后台连接手机用的地址
bridge=aceDesktop_mobilePairing  # 桌面壳给页面的配对接口,没有它就不显示图标

require "$build/acecode$suffix" "$host"
if [ "$desktop" = true ]; then
  app="$build/ACECode.app/Contents/MacOS"
  if [ -d "$app" ]; then
    require "$app/acecode-daemon" "$host"
    require "$app/ACECode" "$bridge"
  else
    require "$build/acecode-desktop$suffix" "$bridge"
  fi
fi
