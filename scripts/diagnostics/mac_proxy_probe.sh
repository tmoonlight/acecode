#!/bin/sh
# Builds mac_proxy_probe.cpp with the compiler and libcurl that ship with macOS
# (Xcode command line tools) and runs it. Nothing is installed.
#
#   sh scripts/diagnostics/mac_proxy_probe.sh
#   sh scripts/diagnostics/mac_proxy_probe.sh --proxy http://proxy-host:8080
#   sh scripts/diagnostics/mac_proxy_probe.sh --target https://example.com/ --pac http://host/proxy.pac
#
# The last line (RESULT: ...) says whether the system PAC script could be
# evaluated and whether the proxy accepts the current login's Kerberos ticket.
set -e
dir=$(cd "$(dirname "$0")" && pwd)
out="${TMPDIR:-/tmp}/acecode_mac_proxy_probe.$$"
c++ -std=c++17 -O1 "$dir/mac_proxy_probe.cpp" -o "$out" -lcurl \
    -framework CoreFoundation -framework CFNetwork -framework SystemConfiguration
echo "[ticket] $(klist 2>&1 | grep -i -m 1 'principal' || echo 'no Kerberos ticket (klist shows none)')"
set +e
"$out" "$@"
status=$?
rm -f "$out"
exit $status
