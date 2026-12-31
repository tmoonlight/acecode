# open-web.command 与 connect-phone.command 共用:启动虚拟机,按配置拼出 compose 命令。
export PATH="$HOME/.local/bin:$PATH"
project="${ACE_PROJECT:-acecode-dev}"
trap '[[ $? == 0 ]] || echo "没有完成,上面是原因。"' EXIT

start_machine() {
    [[ "$(limactl list acecode --format '{{.Status}}' </dev/null)" == Running ]] && return
    echo "启动虚拟机(约一分钟)"
    limactl start acecode </dev/null
}
# Mac 的局域网地址。换了 Wi-Fi 后再运行一次脚本即可更新,手机也会按本机名找过来。
lan_address() {
    local item
    for item in $(networksetup -listallhardwareports | awk '/^Device: en/ {print $2}'); do
        ipconfig getifaddr "$item" 2>/dev/null && return
    done
    echo "没有找到局域网地址,请先连上网络。" >&2
    return 1
}
compose=()
prepare_compose() {
    compose=(docker --context acecode compose -p "$project" -f compose.yaml -f compose.web.yaml)
    [[ -f cloud.env ]] || return 0
    set -a
    source ./cloud.env
    set +a
    compose+=(-f compose.phone.yaml)
    if [[ "$ACE_RELAY" == local ]]; then
        local ip name
        ip="$(lan_address)"
        name="$(scutil --get LocalHostName)"
        export ACE_RELAY_URL="ws://$ip:8765/mobile/v1" ACE_RELAY_DIAL="ws://relay:8765/mobile/v1"
        export ACE_RELAY_ALIAS="ws://$name.local:8765/mobile/v1"
        # 端口只有一个。另一个实例已经带着中继在跑时共用它,不再起第二个。
        local owner
        owner="$(docker --context acecode ps --filter publish=8765 --format '{{.Label "com.docker.compose.project"}}' 2>/dev/null </dev/null || true)"
        if [[ -n "$owner" && "$owner" != "$project" ]]; then export ACE_RELAY_DIAL="ws://172.17.0.1:8765/mobile/v1"
        else compose+=(-f compose.relay.yaml); fi
    else
        export ACE_RELAY_URL="$ACE_RELAY" ACE_RELAY_DIAL="" ACE_RELAY_ALIAS=""
    fi
}
start_instance() {
    echo "启动实例"
    "${compose[@]}" up -d --wait "$@" </dev/null
}
# 把 /workspace 登记成项目,可以重复执行。
register_workspace() {
    "${compose[@]}" exec -T runtime sh -c '
        printf "X-ACECode-Token: %s\n" "$(cat /run/acecode/token)" |
            curl --noproxy "*" -sS --fail --max-time 20 -H @- -H "Content-Type: application/json" \
                -d "{\"cwd\":\"/workspace\"}" -o /dev/null http://127.0.0.1:12399/api/workspaces' </dev/null
}
