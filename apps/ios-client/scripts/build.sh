#!/usr/bin/env bash
# Build the iOS client: the core and the embed library for the device and the simulator (CMake, iOS toolchain), one
# UnrealNGCore.xcframework, the runtime data, then the app (xcodebuild). Everything goes to apps/ios-client/build/
# (git-ignored) and the repository's cmake-build-ios-{device,sim}/.
#
#   apps/ios-client/scripts/build.sh                 simulator app (unsigned)
#   apps/ios-client/scripts/build.sh --run           ... installed and started in a booted (or the first) iPhone simulator
#                                                    (UNREAL_WEBAPI_PORT / _CLI_ / _MCP_PORT pass on to the app)
#   apps/ios-client/scripts/build.sh --device        device app too: DEVELOPMENT_TEAM=<team id> signs it
#   apps/ios-client/scripts/build.sh --core-only     only the xcframework and the data
#
# Needs Xcode (xcodebuild, the iOS SDKs), CMake 3.20+ and Ninja.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app="$(cd "$here/.." && pwd)"
root="$(cd "$app/../.." && pwd)"
out="$app/build"
jobs="${UNREAL_IOS_JOBS:-$(( $(sysctl -n hw.ncpu) / 2 ))}"

device=0 run=0 core_only=0
for arg in "$@"; do
    case "$arg" in
        --device) device=1 ;;
        --run) run=1 ;;
        --core-only) core_only=1 ;;
        -h|--help) sed -n '2,12p' "$0"; exit 0 ;;
        *) echo "unknown option: $arg" >&2; exit 2 ;;
    esac
done

xcodebuild -version >/dev/null 2>&1 || { echo "error: xcodebuild needs Xcode (xcode-select -s /Applications/Xcode.app)" >&2; exit 1; }

# configure_and_build <sdk> <build dir>
configure_and_build() {
    local sdk="$1" dir="$2"
    cmake -S "$root" -B "$dir" -G Ninja \
        -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT="$sdk" -DCMAKE_OSX_ARCHITECTURES=arm64 \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_QT_APPS=OFF -DTESTS=OFF -DBENCHMARKS=OFF -DBUILD_TESTCLIENT=OFF -DBUILD_POC=OFF \
        -DENABLE_PYTHON_AUTOMATION=OFF -DENABLE_CONTROLLERS=OFF -DUNREAL_EMBED=ON \
        -DTRANTOR_USE_TLS=none -DBUILD_C-ARES=OFF >/dev/null
    nice -n 10 cmake --build "$dir" --target unrealng_embed runtime-data -j "$jobs" ${UNREAL_IOS_KEEP_GOING:+-- -k 0}
}

# merge <sdk> <build dir> <output .a>: the embed library and every static library of the core it needs as one
# relocatable object in one archive. A plain libtool merge keeps members with the same file name from different
# libraries (machines.cpp.o of the core and of Lua), which dsymutil then skips; after `ld -r` its debug map points
# into the build directories' own archives (only members named alike inside one library are skipped there)
merge() {
    local sdk="$1" dir="$2" lib="$3" platform
    [ "$sdk" = iphoneos ] && platform=ios || platform=ios-simulator
    mkdir -p "$(dirname "$lib")"
    rm -f "$lib" "$lib.o"
    # shellcheck disable=SC2046
    xcrun -sdk "$sdk" ld -r -arch arm64 -platform_version "$platform" 16.0 "$(xcrun -sdk "$sdk" --show-sdk-version)" \
        -all_load $(find "$dir" -name '*.a' -not -path '*/CMakeFiles/*' | sort) -o "$lib.o"
    libtool -static -o "$lib" "$lib.o"
    rm -f "$lib.o"
}

echo "==> core for the device (iphoneos)"
configure_and_build iphoneos "$root/cmake-build-ios-device"
echo "==> core for the simulator (iphonesimulator)"
configure_and_build iphonesimulator "$root/cmake-build-ios-sim"

echo "==> UnrealNGCore.xcframework"
merge iphoneos "$root/cmake-build-ios-device" "$out/lib/device/libUnrealNGCore.a"
merge iphonesimulator "$root/cmake-build-ios-sim" "$out/lib/sim/libUnrealNGCore.a"
rm -rf "$out/UnrealNGCore.xcframework"
xcodebuild -create-xcframework \
    -library "$out/lib/device/libUnrealNGCore.a" -headers "$app/embed/include" \
    -library "$out/lib/sim/libUnrealNGCore.a" -headers "$app/embed/include" \
    -output "$out/UnrealNGCore.xcframework" >/dev/null

echo "==> runtime data"
rm -rf "$out/data"
mkdir -p "$out/data"
for folder in rom configs fonts symbols boot software testsoft testtapes testsnapshots; do
    [ -d "$root/cmake-build-ios-sim/bin/$folder" ] && cp -R "$root/cmake-build-ios-sim/bin/$folder" "$out/data/"
done
cp -R "$root/core/automation/webapi/resources/html" "$out/data/"

[ "$core_only" = 1 ] && { echo "==> done: $out"; exit 0; }

echo "==> app for the simulator"
nice -n 10 xcodebuild -project "$app/UnrealNG.xcodeproj" -target UnrealNG -configuration Release \
    -sdk iphonesimulator ARCHS=arm64 SYMROOT="$out/xcode" OBJROOT="$out/xcode/obj" CODE_SIGNING_ALLOWED=NO build -quiet
sim_app="$out/xcode/Release-iphonesimulator/UnrealNG.app"
echo "    $sim_app"

if [ "$device" = 1 ]; then
    echo "==> app for the device"
    [ -n "${DEVELOPMENT_TEAM:-}" ] || { echo "error: --device needs DEVELOPMENT_TEAM=<team id>" >&2; exit 1; }
    nice -n 10 xcodebuild -project "$app/UnrealNG.xcodeproj" -target UnrealNG -configuration Release \
        -sdk iphoneos SYMROOT="$out/xcode" OBJROOT="$out/xcode/obj" \
        DEVELOPMENT_TEAM="$DEVELOPMENT_TEAM" -allowProvisioningUpdates build -quiet
    echo "    $out/xcode/Release-iphoneos/UnrealNG.app"
fi

if [ "$run" = 1 ]; then
    udid="$(xcrun simctl list devices booted | sed -n 's/.*(\([0-9A-F-]\{36\}\)) (Booted).*/\1/p' | head -1)"
    if [ -z "$udid" ]; then
        udid="$(xcrun simctl list devices available | grep -m1 'iPhone' | sed -n 's/.*(\([0-9A-F-]\{36\}\)).*/\1/p')"
        xcrun simctl boot "$udid"
    fi
    echo "==> simulator $udid"
    xcrun simctl install "$udid" "$sim_app"
    # The planes' ports from the environment, e.g. UNREAL_WEBAPI_PORT=18090 (the simulator shares the Mac's network)
    for var in UNREAL_WEBAPI_PORT UNREAL_CLI_PORT UNREAL_MCP_PORT; do
        [ -n "${!var:-}" ] && export "SIMCTL_CHILD_$var=${!var}"
    done
    xcrun simctl terminate "$udid" org.unreal-ng.UnrealNG >/dev/null 2>&1 || true
    xcrun simctl launch "$udid" org.unreal-ng.UnrealNG
fi
echo "==> done"
