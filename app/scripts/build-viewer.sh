#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Builds the macOS development viewer (README.md, The macOS viewer) from a
# CMake build tree that has built the in-process guest (runtime's
# libvan_vm.dylib), the kernel package (libvan_kernel.dylib, from
# -DVAN_KERNEL_IMAGE) and the renderer (libvan_gfx.dylib, from
# -DVAN_GFXSTREAM_PREFIX with ANGLE):
#
#   app/scripts/build-viewer.sh --build <cmake build dir> [--configuration Release|Debug]
#
#   1. stages the libraries into <viewer>/lib (the renderer finds
#      libgfxstream_backend.dylib and ANGLE's libGLESv2.dylib beside it,
#      @loader_path) and van/vm.h with a module map (VanVM) into
#      <viewer>/include
#   2. scripts/build-core.sh (VanImages.xcframework) and xcodegen
#   3. xcodebuild of the scheme VirtualAndroidNextViewer, ad hoc signed
#
# <viewer> is $VAN_APP_BUILD_DIR/viewer when VAN_APP_BUILD_DIR is set, else
# .build/app-viewer (project.yml's default VAN_VIEWER_DIR); the application
# is <derived>/viewer/Build/Products/<configuration>/VirtualAndroidNextViewer.app,
# printed at the end. Every step is bounded.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
app="$root/app"
timeout="$root/tools/dev/timeout"
build= configuration=Release
while [ $# -gt 0 ]; do
    case "$1" in
        --build) build=$2; shift 2 ;;
        --configuration) configuration=$2; shift 2 ;;
        *) echo "usage: $0 --build <cmake build dir> [--configuration Release|Debug]" >&2; exit 2 ;;
    esac
done
[ -n "$build" ] && [ -f "$build/CMakeCache.txt" ] || { echo "build-viewer: --build <a CMake build tree>" >&2; exit 2; }
build=$(cd "$build" && pwd)
if [ -n "${VAN_APP_BUILD_DIR:-}" ]; then
    mkdir -p "$VAN_APP_BUILD_DIR"
    VAN_APP_BUILD_DIR=$(cd "$VAN_APP_BUILD_DIR" && pwd)
    export VAN_APP_BUILD_DIR
    viewer="$VAN_APP_BUILD_DIR/viewer"
    core="$VAN_APP_BUILD_DIR/core"
    derived="$VAN_APP_BUILD_DIR/derived"
else
    viewer="$root/.build/app-viewer"
    core="$root/.build/app-core"
    derived="$root/.build/app-derived"
fi
logs="$derived/logs"
mkdir -p "$logs"

prefix=$(sed -n 's/^VAN_GFXSTREAM_PREFIX:PATH=//p' "$build/CMakeCache.txt")
vm_lib="$build/runtime/libvan_vm.dylib"
kernel="$build/runtime/libvan_kernel.dylib"
gfx="$build/gfx/libvan_gfx.dylib"
for f in "$vm_lib" "$kernel" "$gfx" "$prefix/lib/libgfxstream_backend.dylib" "$prefix/lib/libGLESv2.dylib"; do
    [ -f "$f" ] || { echo "build-viewer: $f is missing (build van_vm, van_kernel_package and van_gfx first)" >&2; exit 1; }
done

# 1. the libraries and the module
rm -rf "$viewer"
mkdir -p "$viewer/lib" "$viewer/include/van"
cp "$vm_lib" "$kernel" "$gfx" "$prefix/lib/libgfxstream_backend.dylib" "$prefix/lib/libGLESv2.dylib" "$viewer/lib/"
chmod u+w "$viewer"/lib/*.dylib
# the renderer finds its libraries beside it in the application
"$timeout" 60 install_name_tool -add_rpath @loader_path "$viewer/lib/libvan_gfx.dylib" </dev/null
cp "$root/runtime/include/van/vm.h" "$viewer/include/van/vm.h"
cat >"$viewer/include/module.modulemap" <<'EOF'
module VanVM {
    header "van/vm.h"
    export *
}
EOF

# 2. the images library and the project
"$app/scripts/build-core.sh"
"$timeout" 120 xcodegen generate --spec "$app/project.yml" --project "$app" </dev/null >"$logs/viewer-xcodegen.log" 2>&1 || {
    cat "$logs/viewer-xcodegen.log" >&2
    exit 1
}

# 3. the application, for the macOS the libraries were built for (CMake's
# default is the SDK's)
minos=$("$timeout" 60 otool -l "$viewer/lib/libvan_vm.dylib" </dev/null | awk '/LC_BUILD_VERSION/{b=1} b&&/minos/{print $2; exit}')
[ -n "$minos" ] || { echo "build-viewer: no minimum macOS in libvan_vm.dylib" >&2; exit 1; }
if ! "$timeout" 1800 xcodebuild -project "$app/VirtualAndroidNext.xcodeproj" -scheme VirtualAndroidNextViewer \
    -configuration "$configuration" -destination "platform=macOS,arch=arm64" -derivedDataPath "$derived/viewer" \
    VAN_CORE_DIR="$core" VAN_VIEWER_DIR="$viewer" MACOSX_DEPLOYMENT_TARGET="$minos" build \
    </dev/null >"$logs/viewer-build.log" 2>&1; then
    tail -n 60 "$logs/viewer-build.log" >&2
    echo "build-viewer: xcodebuild failed ($logs/viewer-build.log)" >&2
    exit 1
fi
if grep -E "^(ld: )?warning: |: warning: " "$logs/viewer-build.log" | grep -v "appintentsmetadataprocessor" >&2; then
    echo "build-viewer: the build has warnings ($logs/viewer-build.log)" >&2
    exit 1
fi
product="$derived/viewer/Build/Products/$configuration/VirtualAndroidNextViewer.app"
"$timeout" 120 codesign --verify --deep --strict "$product" </dev/null
echo "build-viewer: $product"
