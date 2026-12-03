#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Builds the native libraries the app links (van_images) with the
# project's CMake presets and packs them into an xcframework:
#
#   <core>/<slice>/                 CMake build trees
#   <core>/VanImages.xcframework    ios-arm64, ios-arm64-simulator,
#                                   macos-arm64 (the model tests)
#
# With --runtime also the guest's libraries (README.md, The guest's
# frameworks) for the iPhone (--gfx-prefix, an iphoneos prefix), for the
# iOS Simulator (--gfx-prefix-simulator, an iphonesimulator prefix) or for
# both, each from one Release build tree of its SDK
# (<core>/ios-device-runtime, <core>/ios-simulator-runtime) with the
# renderer, the kernel image and libslirp (the guest's network:
# third_party/libslirp/fetch.sh into its default cache, which needs the
# network once):
#
#   app/scripts/build-core.sh --runtime --kernel <freestanding kernel ELF> \
#       [--gfx-prefix <gfxstream prefix for iphoneos, with ANGLE>] \
#       [--gfx-prefix-simulator <gfxstream prefix for iphonesimulator, with ANGLE>]
#
#   <core>/VanVM.xcframework        ios-arm64, ios-arm64-simulator (the
#                                   slices built): VanVM.framework (van/vm.h
#                                   and pack's van/pack.h, module VanVM)
#   <core>/VanKernel.xcframework    the kernel package, the same slices
#   <core>/ios-<sdk>-frameworks/    the slice's VanVM.framework and
#                                   VanKernel.framework (<sdk>: device or
#                                   simulator), the app's framework search
#                                   path of that SDK
#   <core>/ios-<sdk>-renderer/      libvan_gfx.dylib (run path
#                                   @loader_path), libgfxstream_backend.dylib,
#                                   ANGLE's libGLESv2.dylib, and MoltenVK's
#                                   libMoltenVK.dylib where the prefix has it
#   <core>/ios-<sdk>-notices/       the notices of all of them (the project's
#                                   licence, the kernel's NOTICE with its
#                                   source, gfxstream's, ANGLE's and
#                                   libslirp's licences; scripts/notices.py
#                                   stage), which the app embeds as
#                                   Acknowledgements/
#
# A --runtime run removes the slice it does not build, so the guest's
# frameworks of a core are of one revision. <core> is
# $VAN_APP_BUILD_DIR/core when VAN_APP_BUILD_DIR is set, else
# .build/app-core (the default VAN_CORE_DIR of project.yml). The xcframework
# carries images/include/van/images.h and a module map, so Swift code says
# `import VanImages`. Run it before xcodegen/xcodebuild, and again after the
# images library changes.
set -euo pipefail

usage="usage: $0 [--runtime --kernel <kernel ELF> [--gfx-prefix <iphoneos gfxstream prefix>]
       [--gfx-prefix-simulator <iphonesimulator gfxstream prefix>]]"
runtime=no kernel= gfx_device= gfx_simulator=
while [ $# -gt 0 ]; do
    case "$1" in
        --runtime) runtime=yes; shift ;;
        --kernel) kernel=$2; shift 2 ;;
        --gfx-prefix) gfx_device=$2; shift 2 ;;
        --gfx-prefix-simulator) gfx_simulator=$2; shift 2 ;;
        *) echo "$usage" >&2; exit 2 ;;
    esac
done
if [ "$runtime" = yes ]; then
    [ -f "$kernel" ] && { [ -n "$gfx_device" ] || [ -n "$gfx_simulator" ]; } || {
        echo "build-core: --runtime needs --kernel <kernel ELF> and --gfx-prefix and/or --gfx-prefix-simulator" >&2
        exit 2
    }
    for p in "$gfx_device" "$gfx_simulator"; do
        [ -z "$p" ] || [ -f "$p/lib/libgfxstream_backend.dylib" ] || {
            echo "build-core: $p is not a gfxstream prefix (no lib/libgfxstream_backend.dylib)" >&2
            exit 2
        }
    done
    kernel=$(cd "$(dirname "$kernel")" && pwd)/$(basename "$kernel")
    [ -z "$gfx_device" ] || gfx_device=$(cd "$gfx_device" && pwd)
    [ -z "$gfx_simulator" ] || gfx_simulator=$(cd "$gfx_simulator" && pwd)
fi

root=$(cd "$(dirname "$0")/../.." && pwd)
if [ -n "${VAN_APP_BUILD_DIR:-}" ]; then
    mkdir -p "$VAN_APP_BUILD_DIR"
    out="$(cd "$VAN_APP_BUILD_DIR" && pwd)/core"
else
    out="$root/.build/app-core"
fi
timeout="$root/tools/dev/timeout"
limit=${VAN_CORE_BUILD_TIMEOUT:-1800}

# build_slice <name> <targets> <cmake configure arguments...>
build_slice() {
    local name=$1 targets=$2
    shift 2
    "$timeout" "$limit" cmake "$@" -B "$out/$name" </dev/null >"$out/$name.configure.log" 2>&1 || {
        cat "$out/$name.configure.log" >&2
        echo "build-core: configuring $name failed" >&2
        exit 1
    }
    # shellcheck disable=SC2086
    "$timeout" "$limit" cmake --build "$out/$name" --target $targets </dev/null >"$out/$name.build.log" 2>&1 || {
        cat "$out/$name.build.log" >&2
        echo "build-core: building $name failed" >&2
        exit 1
    }
    if grep -q "warning:" "$out/$name.build.log"; then
        grep "warning:" "$out/$name.build.log" >&2
        echo "build-core: $name has warnings" >&2
        exit 1
    fi
}

mkdir -p "$out"
# the app's framework search paths (project.yml): VanVM.framework of the
# SDK with --runtime, else empty, so the app compiles without the guest
mkdir -p "$out/ios-device-frameworks" "$out/ios-simulator-frameworks"
cd "$root"
build_slice ios-device van_images --preset ios-device -DVAN_ENABLE=images
build_slice ios-simulator van_images --preset ios-simulator -DVAN_ENABLE=images
# The macOS slice serves the model tests that run without a Simulator.
build_slice macos van_images --preset host -DVAN_ENABLE=images -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0

headers="$out/headers"
rm -rf "${headers:?}"
mkdir -p "$headers/van"
cp "$root/images/include/van/images.h" "$headers/van/images.h"
cat >"$headers/module.modulemap" <<'EOF'
module VanImages {
    header "van/images.h"
    export *
}
EOF

xcf="$out/VanImages.xcframework"
rm -rf "${xcf:?}"
"$timeout" 300 xcodebuild -create-xcframework \
    -library "$out/ios-device/images/libvan_images.a" -headers "$headers" \
    -library "$out/ios-simulator/images/libvan_images.a" -headers "$headers" \
    -library "$out/macos/images/libvan_images.a" -headers "$headers" \
    -output "$xcf" </dev/null >"$out/xcframework.log" 2>&1 || {
    cat "$out/xcframework.log" >&2
    echo "build-core: xcodebuild -create-xcframework failed" >&2
    exit 1
}
echo "build-core: $xcf"

[ "$runtime" = yes ] || exit 0

# ---- the guest's libraries (--runtime) ---------------------------------------------
# libslirp of the pin (the guest's network, linked into VanVM.framework)
slirp=$("$root/third_party/libslirp/fetch.sh" </dev/null | sed -n 's/^libslirp: //p' | tail -n 1)
[ -f "$slirp/.van-pin" ] || { echo "build-core: no libslirp tree (third_party/libslirp/fetch.sh)" >&2; exit 1; }

# runtime_slice <device|simulator> <preset> <gfxstream prefix of its SDK>
runtime_slice() {
    local sdk=$1 preset=$2 gfx_prefix=$3
    local rt="$out/ios-$sdk-runtime" stage="$out/ios-$sdk-frameworks" renderer="$out/ios-$sdk-renderer"
    build_slice "ios-$sdk-runtime" "van_vm van_kernel_package van_gfx" --preset "$preset" \
        -DCMAKE_BUILD_TYPE=Release -DVAN_ENABLE="engine;images;devices;pack;services;gfx;runtime" \
        -DVAN_GFXSTREAM_PREFIX="$gfx_prefix" -DVAN_KERNEL_IMAGE="$kernel" -DVAN_LIBSLIRP_SOURCE="$slirp"
    rm -rf "${stage:?}"
    mkdir -p "$stage"
    cp -R "$rt/runtime/VanVM.framework" "$rt/runtime/VanKernel.framework" "$stage/"
    # the module: Headers/van/vm.h and van/pack.h (pack's C API, which the
    # framework exports too), Modules/module.modulemap (the application
    # signs the frameworks again when it embeds them)
    mkdir -p "$stage/VanVM.framework/Headers/van" "$stage/VanVM.framework/Modules"
    cp "$root/runtime/include/van/vm.h" "$stage/VanVM.framework/Headers/van/vm.h"
    cp "$root/pack/include/van/pack.h" "$stage/VanVM.framework/Headers/van/pack.h"
    cat >"$stage/VanVM.framework/Modules/module.modulemap" <<'EOF'
framework module VanVM {
    header "van/vm.h"
    header "van/pack.h"
    export *
}
EOF
    rm -rf "${renderer:?}"
    mkdir -p "$renderer"
    cp "$rt/gfx/libvan_gfx.dylib" "$gfx_prefix/lib/libgfxstream_backend.dylib" "$gfx_prefix/lib/libGLESv2.dylib" \
        "$renderer/"
    # the renderer's Vulkan (gfx/README.md, Vulkan), where the prefix has it
    [ ! -f "$gfx_prefix/lib/libMoltenVK.dylib" ] || cp "$gfx_prefix/lib/libMoltenVK.dylib" "$renderer/"
    chmod u+w "$renderer"/*.dylib
    # the renderer finds its libraries beside it in the application
    "$timeout" 60 install_name_tool -add_rpath @loader_path "$renderer/libvan_gfx.dylib" </dev/null
    echo "build-core: $renderer"
    "$timeout" 300 python3 -I -B "$root/app/scripts/notices.py" stage --root "$root" \
        --out "$out/ios-$sdk-notices" --kernel "$kernel" --gfx-prefix "$gfx_prefix" --slirp "$slirp" </dev/null
}

# drop_slice <device|simulator>: the slice this run does not build
drop_slice() {
    rm -rf "${out:?}/ios-$1-frameworks" "${out:?}/ios-$1-renderer" "${out:?}/ios-$1-notices"
    mkdir -p "$out/ios-$1-frameworks"
}

if [ -n "$gfx_device" ]; then runtime_slice device ios-device "$gfx_device"; else drop_slice device; fi
if [ -n "$gfx_simulator" ]; then
    runtime_slice simulator ios-simulator "$gfx_simulator"
else
    drop_slice simulator
fi
for fw in VanVM VanKernel; do
    slices=()
    for sdk in device simulator; do
        if [ -d "$out/ios-$sdk-frameworks/$fw.framework" ]; then
            slices+=(-framework "$out/ios-$sdk-frameworks/$fw.framework")
        fi
    done
    rm -rf "${out:?}/$fw.xcframework"
    "$timeout" 300 xcodebuild -create-xcframework "${slices[@]}" -output "$out/$fw.xcframework" \
        </dev/null >"$out/$fw.xcframework.log" 2>&1 || {
        cat "$out/$fw.xcframework.log" >&2
        echo "build-core: xcodebuild -create-xcframework ($fw) failed" >&2
        exit 1
    }
    echo "build-core: $out/$fw.xcframework"
done
