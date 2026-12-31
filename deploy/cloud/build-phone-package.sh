#!/bin/bash
# 生成 Dockerfile.phone 要用的包:在 Linux(或 Lima 编译机)里编译带手机模块的 ACECode、中继和配对工具。
# 官方发行包带上手机模块之后就不再需要这个脚本。
# 用法:build-phone-package.sh <acecode 源码> <acecode-mobile 源码> <vcpkg 目录> <输出目录>
set -euo pipefail
[[ "$(uname -s)" == Linux && $# == 4 ]] || { sed -n '2,5p' "$0"; exit 2; }
source="$(cd "$1" && pwd)" mobile="$(cd "$2" && pwd)" vcpkg="$(cd "$3" && pwd)"
mkdir -p "$4"; out="$(cd "$4" && pwd)"
case "$(uname -m)" in aarch64) triplet=arm64-linux arch=arm64 ;; x86_64) triplet=x64-linux arch=amd64 ;; *) echo "不支持的架构"; exit 2 ;; esac
work="${ACE_BUILD_DIR:-$HOME/acecode-phone-build}"

cmake -S "$source" -B "$work/ace" -G Ninja -DCMAKE_BUILD_TYPE=MinSizeRel -DBUILD_TESTING=OFF \
    -DCMAKE_TOOLCHAIN_FILE="$vcpkg/scripts/buildsystems/vcpkg.cmake" -DVCPKG_TARGET_TRIPLET="$triplet" \
    -DVCPKG_OVERLAY_PORTS="$source/ports" -DACECODE_ENABLE_MOBILE_REMOTE=ON -DACECODE_MOBILE_ROOT="$mobile"
cmake --build "$work/ace" --target acecode
cmake -S "$mobile" -B "$work/mobile" -G Ninja -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DCMAKE_PREFIX_PATH="$work/ace/vcpkg_installed/$triplet"
cmake --build "$work/mobile" --target acecode-relay ace-mobile-admin

stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
cp "$work/ace/acecode" "$work/mobile/services/acecode-relay/acecode-relay" "$work/mobile/host/ace-mobile-admin" "$stage/"
strip "$stage"/acecode "$stage"/acecode-relay "$stage"/ace-mobile-admin
mkdir -p "$stage/share/acecode"
cp -R "$source/assets/models_dev" "$source/assets/seed" "$stage/share/acecode/"
tar -C "$stage" -czf "$out/acecode-phone-linux-$arch.tar.gz" .
sha256sum "$out/acecode-phone-linux-$arch.tar.gz"
