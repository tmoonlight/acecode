#!/bin/sh
# 启动 ACECode 之前先登记中继地址。地址变了只更新登记,已配对的手机和授权都保留。
set -eu
if [ -n "${ACE_RELAY_URL:-}" ]; then
    umask 077
    mkdir -p "$HOME/.acecode"
    access=/run/acecode/relay-access
    printf '%s\n' "$ACE_RELAY_ACCESS" > "$access"
    unset ACE_RELAY_ACCESS
    (
        set -- cloud "$ACE_RELAY_URL" "$access" "${ACE_CLOUD_NAME:-云电脑}"
        [ -z "${ACE_RELAY_DIAL:-}" ] || set -- "$@" --dial "$ACE_RELAY_DIAL"
        [ -z "${ACE_RELAY_ALIAS:-}" ] || set -- "$@" --alias "$ACE_RELAY_ALIAS"
        exec ace-mobile-admin "$@"
    )
    rm -f "$access"
    umask 022
fi
exec /opt/acecode/acecode "$@"
