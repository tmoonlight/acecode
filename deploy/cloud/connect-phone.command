#!/bin/bash
# 在 Mac 上双击运行:启动云电脑,弹出二维码。用手机 ACECode 的「扫码连接」扫一下就能用。
# 二维码三分钟内有效,只能用一次。中继地址在 cloud.env 里改。
set -euo pipefail
cd "$(dirname "$0")"
source ./instance.sh
qr="${ACE_QR_TOOL:-../../../acecode-mobile/scripts/qr.swift}"
[[ -f "$qr" ]] || { echo "找不到二维码工具:$qr"; exit 1; }

if [[ ! -f cloud.env ]]; then
    umask 077
    sed "s/^ACE_RELAY_ACCESS=.*/ACE_RELAY_ACCESS=$(openssl rand -hex 32)/" cloud.env.example > cloud.env
    umask 022
fi
prepare_compose
if [[ "$ACE_RELAY" == local ]] && ! grep -q "guestPort: 8765" "$HOME/.lima/acecode/lima.yaml"; then
    echo "让局域网里的手机能访问中继(只需一次,虚拟机会重启)"
    limactl stop acecode </dev/null
    limactl edit acecode --tty=false --set '.portForwards += [{"guestPort": 8765, "hostIP": "0.0.0.0"}]' </dev/null
fi
start_machine
start_instance
register_workspace

if [[ -n "${ACE_INVITE_FILE:-}" ]]; then
    "${compose[@]}" exec -T runtime ace-mobile-admin cloud-invite </dev/null > "$ACE_INVITE_FILE"
else
    echo "二维码已弹出,请用手机扫描。"
    "${compose[@]}" exec -T runtime ace-mobile-admin cloud-invite </dev/null | swift "$qr"
fi
