#!/bin/bash
# 在 Mac 上双击运行:启动云端实例,并在默认浏览器里打开它的网页。
# 访问口令在容器每次重启后都会变,所以每次都从容器里现取。
set -euo pipefail
cd "$(dirname "$0")"
source ./instance.sh
port="${ACE_WEB_PORT:-12400}"
start_machine
prepare_compose
start_instance

register_workspace
# 打开网页入口,可以重复执行。
token="$("${compose[@]}" exec -T runtime sh -s <<'IN'
set -eu
token="$(cat /run/acecode/token)"
call() {
    printf 'X-ACECode-Token: %s\n' "$token" |
        curl --noproxy '*' -sS --fail --max-time 20 -H @- -H 'Content-Type: application/json' \
            -X "$1" -d "$3" -o /dev/null "http://127.0.0.1:12399$2"
}
call PUT /api/config/remote-web '{"enabled":true}'
printf '%s' "$token"
IN
)"

# 口令经标准输入交给 curl,不出现在进程参数里。
for _ in $(seq 1 20); do
    if printf 'X-ACECode-Token: %s\n' "$token" |
        curl --noproxy '*' -s --fail --max-time 3 -H @- -o /dev/null "http://127.0.0.1:$port/api/health"; then
        [[ -n "${ACE_NO_OPEN:-}" ]] || open "http://127.0.0.1:$port/?token=$token"
        echo "已就绪:http://127.0.0.1:$port(请用这个脚本打开,直接输入地址没有口令)"
        exit 0
    fi
    sleep 1
done
echo "网页入口 20 秒内没有响应。"
exit 1
