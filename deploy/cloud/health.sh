#!/bin/sh
set -eu
test -s /run/acecode/token
# Pass the local token on stdin, never in process arguments or health logs.
printf 'X-ACECode-Token: %s\n' "$(cat /run/acecode/token)" |
    curl --noproxy '*' --silent --fail --max-time 3 --header @- \
        --output /dev/null http://127.0.0.1:12399/api/health
